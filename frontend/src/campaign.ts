import type { Intent as GameIntent, GameActor, Projectile, Snapshot } from "./protocol-v2";
import { drawWorld } from "./renderer";
import { sign } from "./combat-review/icons";
import { drawCampaignAnalysis } from "./campaign-analysis";
import { originalReview } from "./combat-review/review";
import { frameIndexAt } from "./combat-review/engine";

export type CampaignEvent = {
  tick: number;
  id: number;
  cause: number;
  kind: string;
  detail: string;
  actor: number;
  target: number;
  value: number;
  hp: number;
  base?: number;
  before?: number;
  after?: number;
};
export type CampaignReport = { hp: number; phase: string; dealt: number; taken: number; healing: number; overheal: number; events: CampaignEvent[] };
export type CampaignSignals = {
  statuses: { actor: number; name: string; color: string; count: number }[];
  windups: { actor: number; x: number; y: number; dx: number; dy: number; reach: number; left: number }[];
  strikes?: { actor: number; x: number; y: number; dx: number; dy: number; left: number }[];
  forms: { actor: number; name: string; armor: number; immune: string[] }[];
};
export type CampaignFrame = CampaignSignals & {
  tick: number; actors: (GameActor & { recovery?: number })[]; shots: Projectile[]; exit: boolean;
  level?: number; experience?: number; points?: number; weapon?: string;
};
type CampaignScene = { player: number; rows: string[]; replayPlayer: number; replayRows: string[]; original: CampaignFrame[]; replay: CampaignFrame[] };
export type CampaignComparison = {
  original: CampaignReport; alternative: CampaignReport; omitted: string; same: boolean;
  branch: number; paired: boolean; scene: CampaignScene | null;
};
type Choice = { id: string; name: string };
export type CampaignStudy = {
  encounter: string;
  preset: string;
  matrix?: CampaignStudy[];
  rows: { name: string; runs: number; wins: number; hp: number; hpPercent: number; dealt: number; taken: number; healed: number; ticks: number; minHp: number; maxHp: number; floor: number; rooms: number }[];
};
type CampaignTools = {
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
  comparison: CampaignComparison | null;
  studying: boolean;
  study: CampaignStudy | null;
  recording: string;
  notice: string;
  canSave: boolean;
  opening: boolean;
};
export type CampaignSelection = CampaignTools & { arena: string; encounters: Choice[]; characters: Record<string, string> };
type Sheet = { armor: number; power: number; move: number; attack: number; critical: number; reach: number; maxHp: number };
export type CampaignPlay = CampaignTools & CampaignSignals & {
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
  events: CampaignEvent[];
};
export type CampaignView = CampaignSelection | CampaignPlay;
type Action = Extract<GameIntent, { kind: "campaignAction" }>["action"];

type LabStep = "replay" | "variant" | "study";
const panels = new WeakMap<HTMLElement, {
  panel: HTMLElement; key: string; labKey: string; dialog: HTMLDialogElement; step: LabStep;
  practice: string; character: string; reviewCleanup?: () => void; downloadPending?: boolean;
  variantPage?: string;
}>();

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

function labMenu(doc: Document, items: readonly (readonly [string, string, string, string])[],
                 choose: (id: string) => void): (id: string) => HTMLElement {
  const menu = element(doc, "nav");
  menu.className = "lab-menu";
  menu.setAttribute("aria-label", "What to look at");
  let group = "";
  for (const [id, label, icon, heading] of items) {
    if (group !== heading) {
      group = heading;
      menu.append(element(doc, "p", heading));
    }
    const control = element(doc, "button");
    control.type = "button";
    control.dataset.page = id;
    control.append(sign(icon), element(doc, "span", label));
    control.addEventListener("click", () => choose(id));
    menu.append(control);
  }
  return id => {
    for (const button of menu.querySelectorAll("button")) {
      if (button.dataset.page === id) button.setAttribute("aria-current", "page");
      else button.removeAttribute("aria-current");
    }
    return menu;
  };
}

function eventLabel(event: CampaignEvent): string {
  const sec = (event.tick / 60).toFixed(2);
  if (event.kind === "hit" || event.kind === "critical" || event.kind === "damage") {
    return `${sec}s · ${event.detail} · ${event.value} damage → #${event.target}`;
  }
  if (event.kind === "status") return `${sec}s · ${event.detail} ×${event.value} → #${event.target}`;
  return `${sec}s · ${event.kind}: ${event.detail}`;
}

function journal(doc: Document, events: CampaignEvent[]): HTMLOListElement {
  const list = doc.createElement("ol");
  list.className = "campaign-journal";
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
    list.append(row);
  }
  return list;
}

function drawComparison(doc: Document, parent: HTMLElement, comparison: CampaignComparison,
                        choices: Choice[], emit: (intent: GameIntent) => void, changeEffects: () => void): () => void {
  const { original, alternative } = comparison;
  const verdict = element(doc, "h2", comparison.paired ? `Original · ${comparison.omitted}` : comparison.omitted
    ? `Original ${String.fromCharCode(183)} ${comparison.omitted.startsWith("build:") ? comparison.omitted.slice(6) :
      comparison.omitted.startsWith("weapon:") ? `Switch to weapon ${Number(comparison.omitted.slice(7)) + 1}` :
      "Without " + comparison.omitted.replaceAll("-", " ")}`
    : comparison.same ? "The replay matches" : "The replay does not match");
  if (!comparison.omitted && !comparison.paired) verdict.className = comparison.same ? "good" : "bad";
  const text = (report: CampaignReport) =>
    `${report.phase} · ${report.hp} HP · ${report.dealt} dealt · ${report.taken} taken`;
  const summary = element(doc, "section");
  summary.id = "summary";
  const heading = element(doc, "div");
  heading.className = "verdict";
  const compare = element(doc, "button", "Change effects and replay");
  compare.type = "button";
  compare.className = "primary";
  compare.addEventListener("click", changeEffects);
  heading.append(verdict, compare);
  const compared = original.events.filter((event, index) => {
    const other = alternative.events[index];
    return other && event.tick === other.tick && event.id === other.id && event.kind === other.kind &&
      event.actor === other.actor && event.target === other.target && event.detail === other.detail &&
      event.cause === other.cause && event.value === other.value && event.hp === other.hp &&
      event.base === other.base && event.before === other.before && event.after === other.after;
  }).length;
  const numbers = section(doc, `${compared} of ${Math.max(original.events.length, alternative.events.length)} events identical`);
  numbers.append(element(doc, "p", `Original: ${text(original)}`), element(doc, "p", `Replay: ${text(alternative)}`));
  summary.append(heading, numbers);

  const namespace = "http://www.w3.org/2000/svg";
  const graph = doc.createElementNS(namespace, "svg");
  graph.setAttribute("role", "img");
  graph.setAttribute("aria-label", "Health over the original fight and the replay");
  const eventEnd = (report: CampaignReport) => report.events.at(-1)?.tick ?? 0;
  const end = Math.max(1, eventEnd(original), eventEnd(alternative),
    comparison.scene?.original.at(-1)?.tick ?? 0, comparison.scene?.replay.at(-1)?.tick ?? 0);

  const seek = element(doc, "input");
  seek.type = "range";
  seek.className = "timeline-keyboard";
  seek.min = "0";
  seek.max = String(end);
  seek.value = String(comparison.branch);
  seek.setAttribute("aria-label", "Compare time in the fight");
  const marker = element(doc, "p");
  const inspection = section(doc, "State at this tick");
  const inspected = element(doc, "dl");
  inspection.append(inspected);
  let focused: number[][] = [[], []];
  const watch = element(doc, "div");
  watch.className = "campaign-watch boards";
  const scene = comparison.scene;
  const boards = scene ? ([
    [`Original: ${scene.original[0]?.actors.find(actor => actor.id === scene.player)?.hp ?? original.hp} health`,
      scene.original, scene.rows, scene.player],
    [`${comparison.paired ? "Alternative" : comparison.omitted ? "Changed replay" : "Unchanged replay"}: ${scene.replay[0]?.actors.find(actor => actor.id === scene.replayPlayer)?.hp ?? alternative.hp} health`,
      scene.replay, scene.replayRows, scene.replayPlayer],
  ] as const).map(([label, frames, rows, player]) => {
    const figure = element(doc, "figure");
    const canvas = element(doc, "canvas");
    canvas.setAttribute("aria-label", `${watch.children.length === 0 ? "Original" : "Replay"} fight board`);
    const caption = element(doc, "figcaption", label);
    if (watch.children.length === 0) caption.className = "a";
    figure.append(caption, canvas);
    watch.append(figure);
    return { canvas, frames, rows, player };
  }) : [];
  const drawBoards = (tick: number) => {
    if (!scene) return;
    if (inspection.open) inspected.replaceChildren();
    for (const [index, { canvas, frames, rows, player }] of boards.entries()) {
      const frame = frames[frameIndexAt(frames, tick)];
      if (!frame) continue;
      const context = canvas.getContext("2d");
      if (!context) continue;
      const snapshot: Snapshot = {
        type: "snapshot", session: 0, runId: 1, floorId: 1, tick: frame.tick, revision: 1, ack: 0,
        phase: "running", floor: { rows }, playerId: player, characters: [], entities: frame.actors,
        weapons: [], activeWeaponSlot: -1, playerHealth: frame.actors.find(actor => actor.id === player)?.hp ?? 0,
        ticksUntilAttack: 0, exitAvailable: frame.exit, projectiles: frame.shots,
      };
      drawWorld(context, [snapshot], 1, frame, focused[index]);
      if (inspection.open) {
        const selected = focused[index].length ? focused[index] : [player];
        const name = index === 0 ? "Original" : "Replay";
        for (const actor of frame.actors.filter(actor => selected.includes(actor.id))) {
          const conditions = frame.statuses.filter(status => status.actor === actor.id)
            .map(status => `${status.name} ×${status.count}`);
          const windup = frame.windups.find(prep => prep.actor === actor.id);
          const fields = [`${actor.hp} HP`, `tile ${actor.x}, ${actor.y}`, ...conditions];
          if (windup) fields.push(`winds up for ${windup.left} more ticks`);
          if (actor.recovery !== undefined) fields.push(`${actor.recovery} ticks until ready`);
          if (actor.id === player && frame.level !== undefined) {
            fields.push(`level ${frame.level}`, `${frame.experience} XP`, `${frame.points} skill points`);
            if (frame.weapon) fields.push(frame.weapon.replaceAll("-", " "));
          }
          inspected.append(element(doc, "dt", `${name} · ${actor.definition.replaceAll("-", " ")} #${actor.id}`),
            element(doc, "dd", fields.join(" · ")));
        }
      }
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
    kind: "campaignAction", action: "branch", id: `${Math.min(Number(seek.value), Math.max(0, end - 1))}:${branch.value}`,
  }));
  let playing = false;
  let playbackTimer: ReturnType<typeof setTimeout> | undefined;
  const stopPlayback = () => {
    clearTimeout(playbackTimer);
    playing = false;
    play.textContent = "Play";
  };
  const seekTo = (tick: number) => { seek.value = String(tick); update(); };
  const fullTrace = originalReview(comparison, graph, seekTo, (originalIds, replayIds, tick) => {
    stopPlayback();
    focused = [originalIds, replayIds];
    seekTo(tick);
  });
  const update = () => {
    const tick = Number(seek.value);
    drawBoards(tick);
    fullTrace.at(tick, playing);
    marker.textContent = `${(tick / 60).toFixed(2)} s, tick ${tick} of ${end}`;
  };
  seek.addEventListener("input", update);
  inspection.addEventListener("toggle", update);
  const play = element(doc, "button", "Play");
  play.id = "play";
  play.type = "button";
  const controls = element(doc, "div");
  controls.className = "controls";
  const speedLabel = element(doc, "label", "Speed ");
  const speed = element(doc, "select");
  for (const factor of [0.25, 0.5, 1, 2]) {
    const option = element(doc, "option", `${factor}×`);
    option.value = String(factor);
    speed.append(option);
  }
  speed.value = "1";
  speedLabel.append(speed);
  controls.append(play);
  for (const direction of [-1, 1]) {
    const step = element(doc, "button", direction < 0 ? "−1 tick" : "+1 tick");
    step.type = "button";
    step.addEventListener("click", () => seekTo(Number(seek.value) + direction));
    controls.append(step);
  }
  controls.append(speedLabel, marker);
  play.addEventListener("click", () => {
    if (playing) {
      stopPlayback();
      return;
    }
    playing = true;
    play.textContent = "Pause";
    if (Number(seek.value) >= end) seekTo(0);
    let position = Number(seek.value);
    let previous = performance.now();
    const advance = () => {
      if (!playing || !parent.isConnected) return;
      const current = performance.now();
      position += (current - previous) * .06 * Number(speed.value);
      previous = current;
      const tick = Math.min(end, Math.round(position));
      seekTo(tick);
      if (tick >= end) stopPlayback();
      else playbackTimer = setTimeout(advance, 100);
    };
    advance();
  });
  const review = element(doc, "div");
  review.className = "campaign-review";
  const playback = element(doc, "section");
  playback.className = "time";
  const details = element(doc, "section");
  details.id = "detail";
  const trace = element(doc, "aside");
  trace.append(summary, fullTrace.panel);
  playback.append(controls, graph, seek);
  details.append(fullTrace.final, inspection, drawCampaignAnalysis(doc, comparison));
  if (!comparison.paired) details.append(branch, apply);
  if (comparison.branch) details.append(element(doc, "p", `Change applied at ${(comparison.branch / 60).toFixed(2)}s.`));
  review.append(watch, playback, details, trace);
  parent.append(review);
  update();
  requestAnimationFrame(() => { if (parent.isConnected) drawBoards(Number(seek.value)); });
  const boardSize = new ResizeObserver(() => drawBoards(Number(seek.value)));
  boardSize.observe(watch);
  return () => {
    stopPlayback();
    boardSize.disconnect();
    fullTrace.dispose();
  };
}

function drawStudy(doc: Document, study: CampaignStudy): HTMLElement {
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

async function upload(file: File, emit: (intent: GameIntent) => void): Promise<void> {
  const text = await file.text();
  emit({ kind: "campaignAction", action: "openStart", id: "" });
  for (let at = 0, batches = 0; at < text.length; batches++) {
    let end = Math.min(text.length, at + 2048);
    // Keep a UTF-16 surrogate pair together when the JSON contains a non-BMP character.
    const last = text.charCodeAt(end - 1);
    if (end < text.length && last >= 0xd800 && last <= 0xdbff) end += 1;
    emit({ kind: "campaignAction", action: "openPart", id: text.slice(at, end) });
    at = end;
    if (batches % 16 === 15) await new Promise<void>((ready) => setTimeout(ready, 50));
  }
  emit({ kind: "campaignAction", action: "openFinish", id: "" });
}

function buildEditor(doc: Document, view: CampaignView, action: "setup" | "variant",
                     emit: (intent: GameIntent) => void): void {
  const dialog = element(doc, "dialog");
  dialog.className = "campaign-editor";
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
    emit({ kind: "campaignAction", action, id: JSON.stringify({ character: character.value, items: equipped, skills: selected }) });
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

function floorMap(doc: Document, view: CampaignPlay): SVGSVGElement {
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

export function renderCampaign(root: HTMLElement, view: CampaignView | null, emit: (intent: GameIntent) => void,
                            mount: HTMLElement): void {
  const old = panels.get(root);
  if (view === null) {
    old?.panel.remove();
    old?.dialog.remove();
    old?.reviewCleanup?.();
    panels.delete(root);
    return;
  }
  const doc = root.ownerDocument;
  const state = old ?? {
    panel: element(doc, "section"), key: "", labKey: "", dialog: element(doc, "dialog"),
    step: "replay" as LabStep, practice: "", character: "",
  };
  const { panel, dialog } = state;
  panel.className = "campaign-panel";
  if (!dialog.isConnected) {
    dialog.className = "campaign-lab";
    dialog.setAttribute("aria-label", "Combat lab");
    doc.body.append(dialog);
  }
  if (panel.parentElement !== mount) mount.append(panel);
  const overlay = mount !== root;
  const key = JSON.stringify([view, overlay]);
  if (old?.key === key) return;
  const expanded = new Set([...panel.querySelectorAll("details[open] > summary"), ...dialog.querySelectorAll("details[open] > summary")].map((node) => node.textContent));
  const button = (text: string, action: Action, id: string, disabled = false) => {
    const control = element(doc, "button", text);
    control.type = "button";
    control.disabled = disabled;
    control.addEventListener("click", () => emit({ kind: "campaignAction", action, id }));
    return control;
  };
  const focusKey = doc.activeElement instanceof HTMLElement ? doc.activeElement.dataset.campaignFocus : undefined;
  const restoreFocus = () => {
    if (!focusKey) return;
    [...panel.querySelectorAll<HTMLElement>("[data-campaign-focus]"),
     ...dialog.querySelectorAll<HTMLElement>("[data-campaign-focus]")]
      .find(node => node.dataset.campaignFocus === focusKey)?.focus({ preventScroll: true });
  };
  panel.replaceChildren();
  const launch = element(doc, "button", "Combat lab");
  launch.type = "button";
  const openLab = () => {
    if (!dialog.open) dialog.showModal();
    dialog.querySelector('.campaign-review input[type="range"]')?.dispatchEvent(new Event("input"));
  };
  launch.addEventListener("click", openLab);
  panel.append(launch);
  if (!("encounters" in view)) {
    panel.append(element(doc, "p", `${view.floor} · Room ${view.room}/${view.rooms} · ${view.encounter}`));
    for (const form of view.forms) {
      panel.append(element(doc, "p", `Matriarch: ${form.name} · ${form.armor} armour` +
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
      const end = button("End expedition and review", "stop", "");
      end.addEventListener("click", openLab);
      panel.append(map, sheet, button(view.paused ? "Resume" : "Pause", view.paused ? "resume" : "pause", ""), end);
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
      control.dataset.campaignFocus = `equip-${item.id}`;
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
      control.dataset.campaignFocus = `skill-${skill.id}`;
      skills.append(control);
    }
    const log = section(doc, "Combat journal", expanded.has("Combat journal"));
    log.append(journal(doc, view.events));
    if (!overlay) panel.append(items, skills, log);
  }
  const labKey = JSON.stringify([
    "encounters" in view ? view : null,
    view.canCompare, view.comparison, view.history, view.selected, view.study, view.studying,
    view.alternatives, view.builds, view.canSave, view.recording, view.opening, view.notice, view.pinned,
  ]);
  state.key = key;
  panels.set(root, state);
  if (state.labKey === labKey) {
    restoreFocus();
    return;
  }
  state.labKey = labKey;
  state.reviewCleanup?.();
  state.reviewCleanup = undefined;
  const nav = element(doc, "nav");
  nav.setAttribute("aria-label", "Combat lab steps");
  const playStep = element(doc, "button", "1. Play");
  playStep.type = "button";
  playStep.addEventListener("click", () => dialog.close());
  nav.append(playStep);
  const replay = element(doc, "section");
  const replayTools = section(doc, "Recording tools");
  let practicePanel: HTMLDetailsElement | undefined;
  const variant = element(doc, "section");
  const study = element(doc, "section");
  const results = element(doc, "section");
  results.className = "lab-results";
  replay.className = "lab-controls";
  variant.className = "lab-controls";
  study.className = "lab-controls";
  const content = element(doc, "div");
  content.className = "lab-content";
  const panes = { replay, variant, study };
  const stepButtons = new Map<LabStep, HTMLButtonElement>();
  const showStep = (step: LabStep) => {
    state.step = step;
    content.dataset.step = step;
    content.dataset.recording = String(!!view.comparison);
    for (const [name, control] of stepButtons) {
      if (name === step) control.setAttribute("aria-current", "page");
      else control.removeAttribute("aria-current");
      panes[name].hidden = name !== step;
    }
    results.hidden = !view.comparison || (step !== "replay" && (step !== "variant" || state.variantPage !== "watch"));
    variantPage.hidden = step !== "variant" || (state.variantPage === "watch" && !!view.comparison);
    studyResults.hidden = step !== "study";
    studyOverview.hidden = step !== "study";
    if (!results.hidden && dialog.open) {
      results.querySelector('input[type="range"]')?.dispatchEvent(new Event("input"));
    }
  };
  for (const [name, label] of [
    ["replay", "2. Replay unchanged"], ["variant", "3. Replay with other effects"], ["study", "4. Compare builds"],
  ] as const) {
    const control = element(doc, "button", label);
    control.type = "button";
    control.addEventListener("click", () => showStep(name));
    nav.append(control);
    stepButtons.set(name, control);
  }
  const files = element(doc, "div");
  files.className = "files";
  const open = element(doc, "input");
  open.type = "file";
  open.accept = ".dcdc-fight";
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
    else void upload(file, emit).catch(() => { notice.textContent = "The recording could not be read."; });
  });
  files.append(open, chooseFile);
  if (!view.recording) {
    const save = button("Save recording", "save", "", !view.canSave);
    save.addEventListener("click", () => { state.downloadPending = true; });
    files.prepend(save);
  }
  if (view.recording) {
    const download = element(doc, "button", "Save recording");
    download.type = "button";
    const saveFile = () => {
      const url = URL.createObjectURL(new Blob([view.recording], { type: "application/json" }));
      const link = doc.createElement("a");
      link.href = url;
      link.download = "dcdc-combat.dcdc-fight";
      link.click();
      setTimeout(() => URL.revokeObjectURL(url), 1000);
    };
    download.addEventListener("click", saveFile);
    if (state.downloadPending) {
      state.downloadPending = false;
      saveFile();
    }
    files.prepend(download);
  }
  notice.className = /opened and .*verified|Recording ready to download/.test(view.notice) ? "lab-notice quiet" : "lab-notice";
  if ("encounters" in view) {
    const practice = section(doc, "Practice an encounter", expanded.has("Practice an encounter"));
    practicePanel = practice;
    const encounter = element(doc, "select");
    encounter.setAttribute("aria-label", "Practice encounter");
    for (const choice of view.encounters) {
      const option = element(doc, "option", choice.name);
      option.value = choice.id;
      encounter.append(option);
    }
    if (state.practice) encounter.value = state.practice;
    encounter.addEventListener("change", () => { state.practice = encounter.value; });
    const hero = element(doc, "select");
    hero.setAttribute("aria-label", "Practice character");
    for (const choice of view.characterCatalogue) {
      const option = element(doc, "option", choice.name);
      option.value = choice.id;
      hero.append(option);
    }
    if (state.character) hero.value = state.character;
    hero.addEventListener("change", () => { state.character = hero.value; });
    const setup = element(doc, "button", "Configure practice build");
    setup.type = "button";
    setup.addEventListener("click", () => buildEditor(doc, view, "setup", emit));
    const start = element(doc, "button", "Start practice");
    start.type = "button";
    start.disabled = encounter.options.length === 0 || hero.options.length === 0;
    start.addEventListener("click", () => {
      emit({ kind: "campaignAction", action: "arena", id: encounter.value });
      emit({ kind: "selectCharacter", definition: hero.value });
      dialog.close();
    });
    practice.append(encounter, hero, setup, start);
    if (!view.comparison) replay.append(practice);
  }
  if (!view.canCompare) {
    replay.prepend(element(doc, "p", "Finish a fight or open a recording to replay it."));
  }
  const studyLabel = view.studying ? "Studying builds…" : "Study builds · 8 seeds each";
  study.append(button(studyLabel, "study", "encounters" in view ? view.arena : "", view.studying),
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
    run.addEventListener("click", () => emit({ kind: "campaignAction", action: "ablation", id: build.value }));
    study.append(build, run);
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
  advance.addEventListener("click", () => emit({ kind: "campaignAction", action: "studyMode",
    id: `${grouping.value}:${seeds.value}:${grouping.value === "parts" ? preset.value : ""}` }));
  advanced.append(grouping, seeds, preset, advance);
  study.append(advanced);
  const studyResults = element(doc, "section");
  studyResults.className = "lab-study-results";
  studyResults.append(element(doc, "h2", "Which build is best where"));
  const selectStudy = labMenu(doc, [
    ["rooms", "Rooms", "map", "Which build is best"],
    ["portals", "Portals", "portal", "Which build is best"],
    ["characters", "Builds by character", "person", "Which build is best"],
    ["expedition", "Expeditions", "flag", "Which build is best"],
    ["parts", "What each part is worth", "bag", "What each part is worth"],
  ], mode => {
    selectStudy(mode);
    grouping.value = mode;
    advance.click();
  });
  const studyOverview = selectStudy(view.study?.matrix?.length === 6 ? "portals" :
    view.study?.matrix?.length === 16 ? "rooms" :
    view.study?.encounter === "Complete expedition" ? "expedition" : "");
  const variantPage = element(doc, "section");
  variantPage.className = "lab-study-results";
  const settings = element(doc, "div");
  const overview = element(doc, "div");
  const trials = element(doc, "div");
  settings.className = "lab-action-row";
  trials.className = "lab-action-row";
  settings.append(element(doc, "h2", "Change the rerun"));
  trials.append(element(doc, "h2", "Turning points, what if and luck"));
  const variantMenu = labMenu(doc, [
    ["overview", "Overview", "grid", "The result"],
    ["trials", "Turning points, what if and luck", "dice", "The result"],
    ["watch", "Watch", "play", "The fight"],
    ["setup", "Change the rerun", "pencil", "Try something else"],
  ], page => {
    state.variantPage = page;
    visitVariant();
    showStep("variant");
  });
  const visitVariant = () => {
    const page = state.variantPage ?? "setup";
    if (!variant.firstElementChild) variant.append(variantMenu(page));
    else variantMenu(page);
    variantPage.replaceChildren(page === "overview" ? overview : page === "trials" ? trials : settings);
  };
  if (!view.canCompare) settings.append(element(doc, "p", "Choose a recording in Replay unchanged to try other effects."));
  if (view.comparison) {
    const analysis = drawCampaignAnalysis(doc, view.comparison);
    if (analysis instanceof HTMLDetailsElement) analysis.open = true;
    overview.append(element(doc, "h2", "What changed?"), analysis);
  } else overview.append(element(doc, "p", "Choose a recording to see the comparison."));
  studyResults.append(study);
  if (view.study) {
    const replayStudy = /^(Luck|Turning points|What-if):/.test(view.study.encounter);
    (replayStudy ? trials : studyResults).append(drawStudy(doc, view.study));
  }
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
      cross.addEventListener("click", () => emit({ kind: "campaignAction", action: "compareHistory", id: target.value }));
      settings.append(target, cross);
    }
    select.addEventListener("change", () => emit({ kind: "campaignAction", action: "history", id: select.value }));
    if (view.history.length > 1 || !view.comparison) replay.prepend(select);
  }
  if (view.canCompare) {
    const custom = element(doc, "button", "Configure replay variant");
    custom.type = "button";
    custom.addEventListener("click", () => buildEditor(doc, view, "variant", emit));
    settings.append(custom);
    if (!view.comparison) replay.append(button("Replay unchanged", "compare", ""));
    (view.comparison ? replayTools : replay).append(button("Pin current recording", "pin", ""));
    if (view.pinned) settings.append(button("Compare with pinned recording", "comparePinned", ""));
    const picker = doc.createElement("select");
    picker.setAttribute("aria-label", "Compare an item, skill or build");
    picker.dataset.campaignFocus = "what-if";
    const none = element(doc, "option", "Choose a comparison");
    none.value = "";
    picker.append(none);
    for (const choice of [...view.alternatives, ...view.builds]) {
      const option = element(doc, "option", choice.id.startsWith("build:") ? `Build: ${choice.name}` : `Without ${choice.name}`);
      option.value = choice.id;
      picker.append(option);
  }
  picker.value = view.comparison?.omitted ?? "";
  picker.addEventListener("change", () => emit({ kind: "campaignAction", action: "compare", id: picker.value }));
  settings.append(picker);
  const piece = element(doc, "select");
  piece.setAttribute("aria-label", "Recorded build part");
  for (const choice of view.alternatives) {
    const option = element(doc, "option", choice.name);
    option.value = choice.id;
    piece.append(option);
  }
  if (piece.length) {
    trials.append(piece);
    for (const [mode, title] of [["replacements", "Test same-slot replacements"], ["turns", "Find turning points"]]) {
      const control = element(doc, "button", title);
      control.type = "button";
      control.disabled = view.studying;
      control.addEventListener("click", () => emit({ kind: "campaignAction", action: "replayStudy", id: mode + ":" + piece.value }));
      trials.append(control);
    }
  }
  trials.append(button("Test luck over 32 rolls", "replayStudy", "luck", view.studying));
  if (view.comparison) state.reviewCleanup = drawComparison(doc, results, view.comparison,
    [...view.alternatives, ...view.builds], emit, () => {
      state.variantPage = "setup";
      visitVariant();
      showStep("variant");
    });
  }
  const header = element(doc, "header");
  header.append(nav, files);
  visitVariant();
  content.append(replay, variant, variantPage, studyOverview, studyResults, results);
  dialog.replaceChildren(header, content, notice);
  showStep(state.step);
  const replayControls = results.querySelector(".campaign-review > aside");
  if (replayControls) {
    if (replay.childNodes.length) replayControls.prepend(replay);
    else replay.hidden = true;
    const detail = results.querySelector("#detail");
    if (practicePanel) detail?.append(practicePanel);
    detail?.append(replayTools);
  }
  restoreFocus();
}
