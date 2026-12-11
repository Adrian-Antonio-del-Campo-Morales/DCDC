import type { CampaignComparison, CampaignEvent } from "./campaign";

type Measure = [string, (event: CampaignEvent) => boolean, (event: CampaignEvent) => string];
const detail = (e: CampaignEvent) => e.detail;
const damage = (e: CampaignEvent) => ["hit", "critical", "damage"].includes(e.kind);
const measure = (name: string, kind: string): Measure => [name, e => e.kind === kind, detail];

export function drawCampaignAnalysis(doc: Document, comparison: CampaignComparison): HTMLElement {
  const { original, alternative } = comparison;
  const player = comparison.scene?.player ?? 1;
  const measures: Measure[] = [
    ["Outgoing damage", e => damage(e) && e.actor === player, detail],
    ["Incoming damage", e => damage(e) && e.target === player, detail],
    ["Mitigation dealt", e => e.kind === "mitigated" && e.actor === player, detail],
    ["Mitigation received", e => e.kind === "mitigated" && e.target === player, detail],
    measure("Healing", "heal"), measure("Overheal by source", "overheal"),
    measure("Attack attempts", "attack"), measure("Misses", "miss"), measure("Noncritical hits", "hit"),
    measure("Critical hits", "critical"), measure("Statuses applied", "status"),
    measure("Status damage and secondary strikes", "damage"),
    ["Damage by actor", damage, e => `Actor ${e.actor}`],
    ["Damage by target", damage, e => `Actor ${e.target}`],
    measure("Enemy arrivals", "spawn"), measure("Defeats", "defeat"), measure("Windups", "windup"),
    ["Combat by five-second interval", () => true, e => `${Math.floor(e.tick / 300) * 5}s`],
  ];
  const panel = doc.createElement("details");
  panel.className = "campaign__section";
  const summary = doc.createElement("summary");
  summary.textContent = "Combat analysis";
  const healing = doc.createElement("p");
  healing.textContent = `Healing ${original.healing} / ${alternative.healing} · Overheal ${original.overheal} / ${alternative.overheal}`;
  const picker = doc.createElement("select");
  picker.setAttribute("aria-label", "Combat analysis view");
  for (const [label] of measures) picker.add(new Option(label));
  const table = doc.createElement("table");
  const render = () => {
    const [, accepts, group] = measures[picker.selectedIndex];
    const totals = new Map<string, number[]>();
    [original.events, alternative.events].forEach((events, index) => {
      for (const event of events) {
        if (!accepts(event)) continue;
        const key = group(event);
        const row = totals.get(key) ?? [0, 0, 0, 0];
        row[index * 2] += 1;
        row[index * 2 + 1] += event.value;
        totals.set(key, row);
      }
    });
    table.replaceChildren();
    const heading = table.createTHead().insertRow();
    for (const title of ["Source", "Original count", "Original total", "Alternative count", "Alternative total"]) {
      const cell = doc.createElement("th");
      cell.textContent = title;
      heading.append(cell);
    }
    const body = table.createTBody();
    for (const [label, numbers] of totals) {
      const row = body.insertRow();
      for (const cell of [label, ...numbers]) row.insertCell().textContent = String(cell);
    }
  };
  picker.addEventListener("change", render);
  render();
  panel.append(summary, healing, picker, table, drawCausalDifferences(doc, original.events, alternative.events));
  return panel;
}

function signature(event: CampaignEvent): string {
  return `${event.kind} · ${event.detail} · ${event.actor} → ${event.target}`;
}

function index(events: CampaignEvent[]): Map<string, CampaignEvent> {
  const seen = new Map<string, number>();
  return new Map(events.map(event => {
    const key = signature(event);
    const n = (seen.get(key) ?? 0) + 1;
    seen.set(key, n);
    return [key + " #" + n, event];
  }));
}

function trail(event: CampaignEvent | undefined, events: Map<number, CampaignEvent>): string {
  if (!event) return "Absent";
  const parents: string[] = [];
  let cause = events.get(event.cause);
  while (cause && parents.length < 6) {
    parents.push(signature(cause));
    cause = events.get(cause.cause);
  }
  const result = `${(event.tick / 60).toFixed(2)}s · ${event.value}`;
  return parents.length ? result + " ← " + parents.join(" ← ") : result;
}

function drawCausalDifferences(doc: Document, original: CampaignEvent[], alternative: CampaignEvent[]): HTMLElement {
  const left = index(original), right = index(alternative);
  const causes = (events: CampaignEvent[]) => new Map(events.map(event => [event.id, event]));
  const a = causes(original), b = causes(alternative);
  const changes = [...new Set([...left.keys(), ...right.keys()])].map(key => {
    const before = left.get(key), after = right.get(key);
    return { key, tick: Math.min(before?.tick ?? Infinity, after?.tick ?? Infinity),
      before: trail(before, a), after: trail(after, b) };
  }).filter(row => row.before !== row.after).sort((a, b) => a.tick - b.tick);
  const panel = doc.createElement("details");
  const title = doc.createElement("summary");
  title.textContent = changes.length ? `Causal differences · ${changes.length}` : "The causal traces agree";
  const list = doc.createElement("ol");
  for (const row of changes.slice(0, 100)) {
    const line = doc.createElement("li");
    line.textContent = `${row.key} | ${row.before} ⇢ ${row.after}`;
    list.append(line);
  }
  panel.append(title, list);
  return panel;
}
