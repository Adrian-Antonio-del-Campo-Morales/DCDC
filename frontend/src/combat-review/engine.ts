import type { CampaignComparison, CampaignEvent, CampaignFrame } from "../campaign";

export const HERO = 0;
export enum Run { Original, Replay }
export enum Result { Fighting, Won, Lost }
export enum Kind { Swing, Roll, Hit, Miss, Death, End, Apply, Hurt, Spawn, Heal, LevelUp, Upgrade, Burst, Switch, Take, Leave, Strike, Note }
export type Status = { name: string; sign: string };
export type GameEvent = {
  index: number; tick: number; parent: number; kind: Kind; actor: number; target: number;
  value: number; base: number; before: number; after: number; effect: number; status: number;
};
type Fighter = { id: number; name: string; hp: number; x: number | null; y: number | null; swings: number };
const kinds: Record<string, Kind> = {
  attack: Kind.Swing, windup: Kind.Swing, roll: Kind.Roll, hit: Kind.Hit, critical: Kind.Hit,
  miss: Kind.Miss, dodge: Kind.Miss, defeat: Kind.Death, cleared: Kind.End,
  status: Kind.Apply, damage: Kind.Strike, spawn: Kind.Spawn, heal: Kind.Heal, level: Kind.LevelUp,
  upgrade: Kind.Upgrade, switch: Kind.Switch,
};
const signs: Record<string, string> = {
  Bleeding: "blood", Poison: "poison", Chill: "chill", Frozen: "freeze",
};
export const seconds = (ticks: number) => `${(ticks / 60).toFixed(2)} s`;
const displayName = (id: string) => id.replace(/(^|-)([a-z])/g, (_, gap, letter) => (gap ? " " : "") + letter.toUpperCase());

export function frameIndexAt(frames: readonly CampaignFrame[], tick: number): number {
  let left = 0;
  let right = frames.length;
  while (left < right) {
    const middle = Math.floor((left + right) / 2);
    if (frames[middle].tick <= tick) left = middle + 1;
    else right = middle;
  }
  return left - 1;
}

// The original review expects contiguous fighter numbers and an event index for every cause.
// The DCDC wire uses run-local IDs, which also include shots and change across expeditions.
export class Engine {
  readonly arena = {
    names: ["Hero"], types: [{ name: "Hero", hp: 1 }], roster: [] as { type: number; tick: number }[],
    boss: 0, weapons: [] as { name: string }[], finds: [] as { name: string }[],
  };
  private readonly shots: CampaignFrame[][];
  private readonly ids = [new Map<number, number>(), new Map<number, number>()];
  private readonly trace: GameEvent[][];
  private readonly source: CampaignEvent[][];
  private readonly effects: string[] = [];
  private readonly conditions: Status[] = [];

  constructor(comparison: CampaignComparison) {
    const scene = comparison.scene;
    this.shots = [scene?.original ?? [], scene?.replay ?? []];
    this.source = [comparison.original.events, comparison.alternative.events];
    this.ids[0].set(scene?.player ?? 1, HERO);
    this.ids[1].set(scene?.replayPlayer ?? scene?.player ?? 1, HERO);
    const actors = new Map<string, number>();
    for (const run of [Run.Original, Run.Replay]) {
      for (const frame of this.shots[run]) for (const actor of frame.actors) {
        let index = this.ids[run].get(actor.id);
        if (index === undefined) {
          const key = `${actor.id}:${actor.definition}`;
          index = actors.get(key);
          if (index === undefined) {
            index = this.arena.names.length;
            actors.set(key, index);
            const name = displayName(actor.definition);
            let type = this.arena.types.findIndex(fighter => fighter.name === name);
            if (type < 0) type = this.arena.types.push({ name, hp: actor.hp }) - 1;
            const ordinal = this.arena.roster.filter(entry => entry.type === type).length;
            this.arena.names.push(`${name} ${String.fromCharCode(65 + ordinal % 26)}${ordinal >= 26 ? Math.floor(ordinal / 26) : ""}`);
            this.arena.roster.push({ type, tick: frame.tick });
          }
          this.ids[run].set(actor.id, index);
        }
        const type = index === HERO ? 0 : this.arena.roster[index - 1].type;
        this.arena.types[type].hp = Math.max(this.arena.types[type].hp, actor.hp);
        if (actor.boss) this.arena.boss = index;
      }
    }
    this.trace = this.source.map((events, run) => {
      const byId = new Map(events.map((event, index) => [event.id, index]));
      return events.map((event, index) => {
        const actor = this.ids[run].get(event.actor) ?? HERO;
        const target = this.ids[run].get(event.target) ?? actor;
        let kind = kinds[event.kind] ?? Kind.Note;
        let status = -1;
        if (kind === Kind.Apply || (kind === Kind.Strike && this.conditions.some(s => s.name === event.detail))) {
          if (kind === Kind.Strike) kind = Kind.Hurt;
          status = this.conditions.findIndex(s => s.name === event.detail);
          if (status < 0) status = this.conditions.push({ name: event.detail, sign: signs[event.detail] ?? "hourglass" }) - 1;
        }
        let effect = this.effects.indexOf(event.detail);
        if (effect < 0) effect = this.effects.push(event.detail) - 1;
        if (kind === Kind.Hit && event.kind !== "critical") effect = -1;
        if (kind === Kind.Switch) this.arena.weapons[event.value] = { name: displayName(event.detail) };
        return { index, tick: event.tick, parent: byId.get(event.cause) ?? -1, kind, actor, target,
          value: kind === Kind.End ? Result.Won : event.value, base: event.base ?? -1,
          before: event.before ?? -1, after: event.after ?? -1, effect, status };
      });
    });
  }

  events(run: Run) { return this.trace[run]; }
  statuses(_run: Run) { return this.conditions; }
  effectName(_run: Run, effect: number) { return this.effects[effect] ?? ""; }
  full(_run: Run) { return this.arena.types[0].hp; }
  ticks(run: Run) { return this.shots[run].at(-1)?.tick ?? this.trace[run].at(-1)?.tick ?? 0; }
  actorId(run: Run, index: number) {
    for (const [id, who] of this.ids[run]) if (who === index) return id;
  }
  actor(run: Run, tick: number, who: number): Fighter {
    const id = this.actorId(run, who);
    const frames = this.shots[run];
    const index = frameIndexAt(frames, tick);
    const current = frames[index]?.actors.find(candidate => candidate.id === id);
    let seen = current;
    for (let at = index - 1; !seen && id !== undefined && at >= 0; --at) {
      seen = frames[at].actors.find(candidate => candidate.id === id);
    }
    return { id: who, name: this.arena.names[who], hp: current?.hp ?? 0,
      x: seen?.x ?? null, y: seen?.y ?? null,
      swings: this.trace[run].filter(e => e.tick <= tick && e.kind === Kind.Swing && e.actor === who).length };
  }
  state(run: Run, tick: number) {
    return { actors: this.arena.names.map((_, who) => this.actor(run, tick, who)) };
  }
  health(run: Run, who: number) {
    const id = this.actorId(run, who);
    let previous = -1;
    return this.shots[run].flatMap(frame => {
      const value = frame.actors.find(actor => actor.id === id)?.hp ?? 0;
      if (value === previous) return [];
      previous = value;
      return [{ tick: frame.tick, value }];
    });
  }
  describe(run: Run, index: number) {
    const event = this.source[run][index];
    if (!event) return "";
    if (event.kind === "roll" && event.base !== undefined) {
      return `${event.detail}: rolled ${event.value}, needed under ${event.base} (${event.value < event.base ? "passed" : "failed"})`;
    }
    if (event.kind === "damage-adjustment") return `${event.detail}: damage ${event.before} to ${event.after}`;
    if (event.before !== undefined && event.after !== undefined) {
      return `${event.detail} · ${event.base ?? event.value} base · ${event.value} applied · HP ${event.before} → ${event.after}`;
    }
    return `${event.detail} · ${event.kind}${event.value ? " · " + event.value : ""}`;
  }
}
