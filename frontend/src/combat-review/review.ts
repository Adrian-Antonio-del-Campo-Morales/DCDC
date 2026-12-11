import type { CampaignComparison } from "../campaign";
import { el } from "./dom";
import { Engine, Run } from "./engine";
import { sign } from "./icons";
import { TraceLines } from "./lines";
import { Timeline } from "./timeline";
import { LEGEND, Trace, type Line, type Tag } from "./trace";
import { Tree } from "./tree";
import "./review.css";

export function originalReview(
  comparison: CampaignComparison, graph: SVGSVGElement, seek: (tick: number) => void,
  focus: (original: number[], replay: number[], tick: number) => void,
) {
  const engine = new Engine(comparison);
  const timeline = new Timeline(graph, engine, seek);
  graph.id = "timeline";
  const runSelect = el("select", {}, el("option", { value: "0" }, "Original"), el("option", { value: "1" }, "Replay"));
  runSelect.setAttribute("aria-label", "Trace recording");
  runSelect.value = "1";
  const time = el("button", { type: "button" }, "By time");
  const fighter = el("button", { type: "button" }, "By fighter");
  const unfold = el("button", { type: "button" }, "Open all");
  const fold = el("button", { type: "button" }, "Close all");
  const signs = el("div", { id: "signs" });
  signs.setAttribute("aria-label", "Filter combat events");
  const list = el("ol", { className: "tree" });
  const columns = el("div", { id: "columns" },
    el("span", { className: "fold" }), el("span", { className: "line-main" },
      el("span", {}, "Time"), el("span", {}, "Event"), ...["Dealt", "Taken", "Healed", "Kills"].map(label =>
        el("span", { className: "n" }, label))));
  const controls = el("div", { className: "list-head" }, el("h3", { id: "list-title" }, "Trace"));
  if (comparison.omitted || comparison.paired) controls.append(runSelect);
  controls.append(time, fighter, unfold, fold);
  const panel = el("section", {}, controls, signs, el("div", { id: "lines" }, columns, list));
  let byFighter = false;
  let run = Run.Replay;
  let lines: TraceLines;
  let roots: Line[] = [];
  let tick = 0;
  const wanted = new Set<Tag>();
  const tree = new Tree<Line>(list, row => lines.draw(row), row => {
    const involved = new Set(row.about ?? row.who);
    for (const index of row.events) {
      const event = engine.events(run)[index];
      if (event) { involved.add(event.actor); involved.add(event.target); }
    }
    const ids = (which: Run) => [...involved].flatMap(index => {
      const id = engine.actorId(which, index);
      return id === undefined ? [] : [id];
    });
    focus(ids(Run.Original), ids(Run.Replay), row.tick);
    tree.reveal(row.id);
  }, true);

  const filter = () => {
    const matches = (entry: Line) => !wanted.size || [...entry.sum.tags].some(tag => wanted.has(tag));
    const visit = (entry: Line): Line => ({ ...entry, kids: entry.kids.filter(matches).map(visit) });
    tree.show(roots.filter(matches).map(visit));
    tree.at(tick, false);
  };
  const refresh = () => {
    const trace = new Trace(engine, run);
    roots = byFighter ? trace.byFighter : trace.byTime;
    lines = new TraceLines(engine, run, trace);
    lines.scale(roots);
    time.setAttribute("aria-pressed", String(!byFighter));
    fighter.setAttribute("aria-pressed", String(byFighter));
    signs.replaceChildren();
    for (const [id, label] of Object.entries(LEGEND)) {
      const tag = id as Tag;
      if (!roots.some(row => row.sum.tags.has(tag))) continue;
      const count = (rows: Line[]): number => rows.reduce((total, row) =>
        total + (row.tags.includes(tag) ? 1 : 0) + count(row.kids), 0);
      const button = el("button", { type: "button" }, sign(label.icon), label.name, el("b", {}, String(count(roots))));
      button.setAttribute("aria-pressed", String(wanted.has(tag)));
      button.onclick = () => {
        if (wanted.has(tag)) wanted.delete(tag);
        else wanted.add(tag);
        button.setAttribute("aria-pressed", String(wanted.has(tag)));
        signs.classList.toggle("some", wanted.size > 0);
        filter();
      };
      signs.append(button);
    }
    signs.classList.remove("some");
    filter();
  };
  const change = () => { wanted.clear(); refresh(); };
  runSelect.onchange = () => { run = Number(runSelect.value); change(); };
  time.onclick = () => { byFighter = false; change(); };
  fighter.onclick = () => { byFighter = true; change(); };
  unfold.onclick = () => tree.openAll(true);
  fold.onclick = () => tree.openAll(false);
  refresh();

  const a = engine.state(Run.Original, engine.ticks(Run.Original));
  const b = engine.state(Run.Replay, engine.ticks(Run.Replay));
  const table = el("table");
  const heading = table.createTHead().insertRow();
  for (const label of ["Fighter", "HP", "Replay HP", "Position", "Replay position", "Attacks", "Replay attacks"]) {
    heading.append(el("th", { scope: "col" }, label));
  }
  const body = table.createTBody();
  const position = (actor: typeof a.actors[number]) => actor.x === null ? "—" : `${actor.x}, ${actor.y}`;
  for (const original of a.actors) {
    const replay = b.actors[original.id];
    if (original.x === null && replay.x === null) continue;
    const row = body.insertRow();
    for (const value of [original.name, original.x === null ? "—" : original.hp, replay.x === null ? "—" : replay.hp,
      position(original), position(replay), original.swings, replay.swings]) row.insertCell().textContent = String(value);
  }
  const final = el("section", {}, el("h3", {}, `Final state, after tick ${engine.ticks(Run.Original)}`),
    el("div", { className: "scroll" }, table));
  timeline.show();
  return {
    engine, panel, final, dispose: () => timeline.dispose(),
    at(time: number, playing: boolean) { tick = time; timeline.at(time); tree.at(time, playing); },
  };
}
