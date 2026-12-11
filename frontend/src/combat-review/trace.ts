// Turns the flat list of everything that happened in a fight into trees that can be taken in at a glance.
// By time: stretches of the fight, in them each attack, and under it whom it hit and what that set off.
// By fighter: the same events, under whoever they happened to. Every event is in each tree exactly once.
import { Engine, type GameEvent, HERO, Kind, Result, Run, type Status } from './engine';

/** What one can look for. The legend shows them in this order. */
export type Tag = 'hit' | 'crit' | 'taken' | 'strike' | 'status' | 'harm' | 'heal' | 'death' | 'level' | 'weapon' | 'arrive' | 'miss';
export const LEGEND: Record<Tag, { icon: string; name: string }> = {
  death: { icon: 'skull', name: 'Deaths' }, taken: { icon: 'claw', name: 'Blows taken' }, hit: { icon: 'blow', name: 'Hits' }, crit: { icon: 'crit', name: 'Crits' },
  strike: { icon: 'bolt', name: 'Strikes' }, status: { icon: 'hourglass', name: 'Statuses' }, harm: { icon: 'wane', name: 'Over time' }, heal: { icon: 'heal', name: 'Healing' },
  level: { icon: 'level', name: 'Levels' }, weapon: { icon: 'swap', name: 'Weapons' }, arrive: { icon: 'door', name: 'Arrivals' }, miss: { icon: 'miss', name: 'Misses' },
};
/** What a line and everything under it come to. */
interface Sum { dealt: number; taken: number; healed: number; wasted: number; kills: number; crits: number; levels: number; weapons: number; given: Map<number, number>; strikes: Map<number, number>; /** The hero died. */ lost: boolean; won: boolean; tags: Set<Tag> }
export interface Line {
  id: string; tick: number; /** For what goes on for a while. */ end?: number; icon: string; label?: string; /** Who it is about, if that is not clear from the line above. */ who: number[]; /** Who it is about in any case. */ about?: number[]; /** What a death came from. */ cause?: string;
  /** The events this line itself stands for. */ events: number[]; tags: Tag[]; kids: Line[]; sum: Sum; /** A fighter's health before and after. */ bar?: { before: number; after: number; full: number }; crit?: boolean; /** Of little interest. */ dim?: boolean; bold?: boolean;
  /** A roll of the dice, and what it had to stay under. */ dice?: { rolled: number; needed: number }; /** How many there are of it now, or how often. */ count?: number; note?: string; section?: boolean; /** How a fighter ended: when it died and of what. */ fell?: { tick: number; of: string };
}

const empty = (): Sum => ({ dealt: 0, taken: 0, healed: 0, wasted: 0, kills: 0, crits: 0, levels: 0, weapons: 0, given: new Map(), strikes: new Map(), lost: false, won: false, tags: new Set() });
const more = (m: Map<number, number>, k: number, n: number) => m.set(k, (m.get(k) ?? 0) + n);

/** How long a stretch of the fight one section covers, so that there are some ten of them. */
export const stretch = (ticks: number) => [60, 120, 300, 600, 900, 1800].find(s => ticks / s <= 14) ?? 3600;

export class Trace {
  readonly byTime: Line[]; readonly byFighter: Line[]; readonly statuses: Status[]; private events: GameEvent[]; private below = new Map<number, number[]>(); private n = 0;
  constructor(private engine: Engine, private run: Run) {
    this.events = engine.events(run); this.statuses = engine.statuses(run);
    for (const e of this.events) if (e.parent >= 0) { const list = this.below.get(e.parent); if (list) list.push(e.index); else this.below.set(e.parent, [e.index]); }
    this.byTime = this.time(); this.byFighter = this.fighters();
  }

  // --- single lines ----------------------------------------------------------------------------------------

  private line(tick: number, icon: string, more_: Partial<Line> = {}): Line { return { id: `n${this.n++}`, tick, icon, who: [], events: [], tags: [], kids: [], sum: empty(), ...more_ }; }
  private full(who: number) { const { arena } = this.engine; return who === HERO ? this.engine.full(this.run) : arena.types[arena.roster[who - 1].type].hp; }
  private hp(e: GameEvent) { if (e.before < 0 || e.after < 0) return undefined; return { before: e.before, after: e.after, full: this.full(e.target) }; }
  private effect(e: GameEvent) { return this.engine.effectName(this.run, e.effect); }
  private kids(index: number) { return (this.below.get(index) ?? []).map(i => this.events[i]); }

  /** The sign for what somebody died of. */
  private cause(death: GameEvent) {
    const by = this.events[death.parent]; return !by ? undefined : by.kind === Kind.Hurt ? this.statuses[by.status].sign : by.kind !== Kind.Hit ? 'bolt' : by.target === HERO ? 'claw' : by.effect >= 0 ? 'crit' : 'blow';
  }

  /** One event, and what it set off. near: whom the line above is about. */
  private tell(e: GameEvent, near: number): Line {
    const who = e.target === near ? [] : [e.target], is = (icon: string, rest: Partial<Line> = {}) => this.line(e.tick, icon, { who, about: [e.kind === Kind.Hit && e.target === HERO ? e.actor : e.target], events: [e.index], ...rest }); let l: Line;
    switch (e.kind) {
      case Kind.Swing: l = is('blow', { label: 'Begins an attack' }); break;
      case Kind.Hit: l = e.target === HERO ? is('claw', { tags: ['taken'], bar: this.hp(e) }) : is(e.effect >= 0 ? 'crit' : 'blow', { tags: e.effect >= 0 ? ['hit', 'crit'] : ['hit'], bar: this.hp(e), crit: e.effect >= 0 }); break;
      case Kind.Apply: { const s = this.statuses[e.status]; l = is(s.sign, { label: s.name, count: e.value, tags: ['status'] }); break; }
      case Kind.Hurt: { const s = this.statuses[e.status]; l = is(s.sign, { label: s.name, tags: ['harm'], bar: this.hp(e) }); break; }
      case Kind.Burst: case Kind.Strike: l = is('bolt', { label: this.effect(e), tags: ['strike'], bar: this.hp(e) }); break;
      case Kind.Death: l = is('skull', { label: e.target === HERO ? 'The hero dies' : 'dies', who: e.target === HERO ? [] : who, tags: ['death'], bold: true, cause: this.cause(e) }); break;
      case Kind.Heal: l = is('heal', { label: this.effect(e), who: [], tags: ['heal'], note: e.value > e.after - e.before ? `${e.value - (e.after - e.before)} wasted` : '' }); break;
      case Kind.LevelUp: l = is('level', { label: `Level ${e.value}`, who: [], tags: ['level'], bold: true }); break;
      case Kind.Upgrade: l = is('upgrade', { label: this.effect(e), count: e.value, who: [], tags: ['level'] }); break;
      case Kind.Switch: l = is('swap', { label: this.engine.arena.weapons[e.value]?.name ?? 'Another weapon', who: [], tags: ['weapon'] }); break;
      case Kind.Spawn: l = is('door', { tags: ['arrive'], who: [e.target] }); break;
      case Kind.Take: l = is('bag', { label: this.engine.arena.finds[e.value]?.name ?? 'Takes what lies there', who: [] }); break;
      case Kind.Leave: l = is('door', { label: e.value === 4 ? 'Down the stairs' : 'Out through a door', who: [] }); break;
      case Kind.End: l = is(e.value === Result.Won ? 'flag' : 'skull', { label: e.value === Result.Won ? 'Won' : 'Lost', who: [], bold: true }); break;
      case Kind.Roll: l = is('dice', { label: this.effect(e), dice: { rolled: e.value, needed: e.base }, who: [], dim: e.value >= e.base }); break;
      case Kind.Note: l = is('book', { label: this.effect(e), dim: true }); break;
      default: l = is('miss', { who: [], tags: ['miss'], dim: true });
    }
    l.kids = this.follow(this.kids(e.index).filter(k => k.kind !== Kind.Hurt && k.kind !== Kind.End), e.target === HERO && e.kind === Kind.Hit ? e.actor : e.target); return this.settle(l);
  }
  /** What was set off, with the dice folded into one line at the end. */
  private follow(list: GameEvent[], near: number): Line[] {
    const dice = list.filter(e => e.kind === Kind.Roll), rest = list.filter(e => e.kind !== Kind.Roll).map(e => this.tell(e, near)); return dice.length ? [...rest, this.dice(dice)] : rest;
  }
  private dice(rolls: GameEvent[]) { const worked = rolls.filter(e => e.value < e.base).length; return this.settle(this.line(rolls[0].tick, 'dice', { label: `${worked} of ${rolls.length} worked`, dim: true, kids: rolls.map(e => this.tell(e, HERO)) })); }

  /** Adds up a line once its kids are there. */
  private settle(l: Line): Line {
    const s = l.sum = empty(); for (const t of l.tags) s.tags.add(t);
    for (const i of l.events) {
      const e = this.events[i], lost = e.before < 0 ? e.value : e.before - e.after;
      if (e.kind === Kind.Hit || e.kind === Kind.Hurt || e.kind === Kind.Burst || e.kind === Kind.Strike) { if (e.target === HERO) s.taken += lost; else s.dealt += lost; }
      if (e.kind === Kind.Hit && e.actor === HERO && e.effect >= 0) s.crits++;
      if (e.kind === Kind.Strike || e.kind === Kind.Burst) more(s.strikes, e.effect, 1);
      if (e.kind === Kind.Apply) more(s.given, e.status, 1);
      if (e.kind === Kind.Heal) { s.healed += -lost; s.wasted += e.value + lost; }
      if (e.kind === Kind.Death) { if (e.target === HERO) s.lost = true; else s.kills++; }
      if (e.kind === Kind.End) s.won = e.value === Result.Won;
      if (e.kind === Kind.LevelUp || e.kind === Kind.Upgrade) s.levels++; if (e.kind === Kind.Switch) s.weapons++;
    }
    for (const k of l.kids) {
      const t = k.sum; s.dealt += t.dealt; s.taken += t.taken; s.healed += t.healed; s.wasted += t.wasted; s.kills += t.kills; s.crits += t.crits; s.levels += t.levels; s.weapons += t.weapons; s.lost ||= t.lost; s.won ||= t.won;
      for (const [i, n] of t.given) more(s.given, i, n); for (const [i, n] of t.strikes) more(s.strikes, i, n); for (const x of t.tags) s.tags.add(x);
    }
    return l;
  }
  private group(icon: string, kids: Line[], rest: Partial<Line> = {}) { return this.settle(this.line(kids[0].tick, icon, { end: Math.max(...kids.map(k => k.end ?? k.tick)), kids, ...rest })); }

  // --- by time -----------------------------------------------------------------------------------------------

  /** An attack: whoever it hit, and what came of it. With one target, that is one line. */
  private attack(swing: GameEvent): Line {
    const kids = this.kids(swing.index), hits = kids.filter(e => e.kind === Kind.Hit), miss = kids.find(e => e.kind === Kind.Miss), hero = swing.actor === HERO, rolls = kids.filter(e => e.kind === Kind.Roll);
    if (!hits.length) return this.settle(this.line(miss?.tick ?? swing.tick, 'miss', { who: hero ? [] : [swing.actor], label: hero ? (miss ? 'hits nothing' : 'cut short') : miss ? 'misses' : 'cut short', events: miss ? [swing.index, miss.index] : [swing.index], tags: ['miss'], dim: true, kids: rolls.length ? [this.dice(rolls)] : [] }));
    const lines = hits.map(h => { const enemy = hero ? h.target : h.actor, l = this.tell(h, hero ? -1 : HERO), mine = rolls.filter(r => r.target === enemy); if (!hero) l.who = [h.actor]; if (mine.length) { const own = l.kids.filter(k => k.icon === 'dice' && !k.events.length), all = [...mine, ...own.flatMap(k => k.kids.map(x => this.events[x.events[0]]))]; l.kids = [...l.kids.filter(k => !own.includes(k)), this.dice(all)]; } return this.settle(l); });
    lines[0].kids.unshift(...kids.filter(k => k.kind === Kind.Note).map(k => this.tell(k, -1)));
    if (lines.length === 1) { lines[0].events.unshift(swing.index); return this.settle(lines[0]); }
    return this.settle(this.line(hits[0].tick, 'blow', { who: hits.map(h => h.target), events: [swing.index], kids: lines }));
  }
  private time(): Line[] {
    const roots: Line[] = [], arrivals = new Map<number, GameEvent[]>(), hurts: GameEvent[] = [];
    const kidsOfSwing = (e: GameEvent) => this.kids(e.index).some(k => k.kind === Kind.Hit || k.kind === Kind.Miss);
    for (const e of this.events) {
      if (e.kind === Kind.Swing) roots.push(kidsOfSwing(e) ? this.attack(e) : this.tell(e, HERO));
      else if (e.kind === Kind.Hurt) hurts.push(e);
      else if (e.kind === Kind.Spawn) { const list = arrivals.get(e.tick); if (list) list.push(e); else arrivals.set(e.tick, [e]); }
      else if (e.kind === Kind.End || e.parent < 0) roots.push(this.tell(e, HERO));
    }
    for (const list of arrivals.values()) { const kids = list.map(e => this.tell(e, HERO)); roots.push(kids.length === 1 ? kids[0] : this.group('door', kids, { who: list.map(e => e.target) })); }
    const last = Math.max(1, this.engine.ticks(this.run)), step = stretch(last), sections: Line[] = [];
    for (let from = 0; from < last; from += step) {
      const to = Math.min(last, from + step), inside = (t: number) => (t > from || (!from && !t)) && (t <= to || to === last), mine = [...roots.filter(r => inside(r.tick)), ...this.harm(hurts.filter(e => inside(e.tick)), false)].sort((a, b) => a.tick - b.tick);
      const hero = (t: number) => this.engine.actor(this.run, t, HERO).hp;
      const before = sections.at(-1); if (!mine.length && before && !before.kids.length) { before.end = to; before.bar!.after = hero(to); continue; }   // a lull is one line, however long
      sections.push(this.settle(this.line(from, '', { end: to, section: true, kids: Trace.quiet(mine, k => this.group('miss', k, { label: `${k.length} attacks hit nothing`, tags: ['miss'], dim: true })), bar: { before: hero(from), after: hero(to), full: this.full(HERO) } })));
    }
    return sections;
  }
  /** Attacks that came to nothing are one line where they follow each other. */
  private static quiet(list: Line[], fold: (k: Line[]) => Line): Line[] {
    const out: Line[] = []; let run: Line[] = []; const flush = () => { if (run.length > 1) out.push(fold(run)); else out.push(...run); run = []; };
    for (const l of list) if (l.icon === 'miss') run.push(l); else { flush(); out.push(l); }
    flush(); return out;
  }
  /** Damage over time: one line for each status, under it one for each fighter, and only then each time it hurt. */
  private harm(list: GameEvent[], alone: boolean, tell = (e: GameEvent) => this.tell(e, e.target)): Line[] {
    const by = <K>(l: GameEvent[], key: (e: GameEvent) => K) => { const m = new Map<K, GameEvent[]>(); for (const e of l) { const k = key(e); const x = m.get(k); if (x) x.push(e); else m.set(k, [e]); } return [...m.values()]; };
    return by(list, e => e.status).map(all => {
      const s = this.statuses[all[0].status], each = by(all, e => e.target).map(mine => { const kids = mine.map(tell), who = [mine[0].target]; if (kids.length === 1) { kids[0].who = alone ? [] : who; return kids[0]; } return this.group(s.sign, kids, { who: alone ? [] : who, label: s.name, count: kids.length, tags: ['harm'], about: who, bar: { before: mine[0].before, after: mine.at(-1)!.after, full: this.full(who[0]) } }); });
      return each.length === 1 ? each[0] : this.group(s.sign, each, { label: s.name, who: all.map(e => e.target).filter((w, i, a) => a.indexOf(w) === i), tags: ['harm'] });
    });
  }

  // --- by fighter ----------------------------------------------------------------------------------------------

  private fighters(): Line[] {
    const { arena } = this.engine, events = this.events, last = this.engine.ticks(this.run), state = this.engine.state(this.run, last), own = new Map<number, GameEvent[]>(), give = (who: number, e: GameEvent) => { const l = own.get(who); if (l) l.push(e); else own.set(who, [e]); };
    for (const e of events) give(e.kind === Kind.Heal || e.kind === Kind.LevelUp || e.kind === Kind.End ? HERO : e.kind === Kind.Death ? e.target : e.actor !== HERO ? e.actor : e.kind === Kind.Swing || e.kind === Kind.Miss ? HERO : e.target, e);   // what an enemy does to the hero is part of its own story
    const alone = (e: GameEvent): Line => { const kept = this.below; this.below = new Map(); const l = this.tell(e, e.actor === HERO ? e.target : HERO); this.below = kept; return l; };
    const story = (who: number): Line => {
      const list = own.get(who) ?? [], rolls = list.filter(e => e.kind === Kind.Roll), hurts = list.filter(e => e.kind === Kind.Hurt), swings = new Set(list.filter(e => e.kind === Kind.Swing).map(e => e.index)), lines: Line[] = [];
      for (const e of list) {
        if (e.kind === Kind.Roll || e.kind === Kind.Hurt || e.kind === Kind.Miss) continue;
        if (e.kind === Kind.Swing) {   // the hero's attacks are told where they land; an enemy's with its outcome
          const out = this.kids(e.index).filter(k => k.kind === Kind.Miss || (who !== HERO && k.kind === Kind.Hit)); for (const k of out) swings.delete(k.index); const hit = out.find(k => k.kind === Kind.Hit);
          if (who === HERO && !out.length) { lines.push(this.settle(this.line(e.tick, 'blow', { label: `attack ${e.value}`, events: [e.index], dim: true }))); continue; }
          const l = hit ? alone(hit) : this.line(out[0]?.tick ?? e.tick, 'miss', { label: out.length ? 'misses' : 'cut short', tags: ['miss'], dim: true, events: out.map(k => k.index) }); l.who = []; l.events.unshift(e.index); lines.push(this.settle(l)); continue;
        }
        if (e.kind === Kind.Hit && who !== HERO && e.actor === who && e.parent >= 0 && this.events[e.parent]?.kind === Kind.Swing) continue;   // told with its attack
        const l = alone(e); if (who !== HERO) l.who = []; lines.push(l);
      }
      lines.push(...this.harm(hurts, true, alone)); lines.sort((a, b) => a.tick - b.tick);
      const plain = who === HERO ? lines.filter(l => l.icon === 'blow' && l.dim) : [], rest = lines.filter(l => !plain.includes(l)), kids = Trace.quiet(rest, k => this.group('miss', k, { label: `${k.length} attacks hit nothing`, tags: ['miss'], dim: true }));
      if (plain.length) kids.push(this.group('blow', plain, { label: `${plain.length} attacks that hit, told under whom they hit`, dim: true })); if (rolls.length) kids.push(this.dice(rolls));
      const fell = list.find(e => e.kind === Kind.Death && e.target === who), cause = fell && this.cause(fell);
      const came = who === HERO ? 0 : arena.roster[who - 1].tick, hp = state.actors[who]?.hp ?? this.full(who);
      return this.settle(this.line(came, who === HERO ? 'heart' : '', { who: [who], kids, end: fell?.tick ?? last, bar: { before: hp, after: hp, full: this.full(who) }, ...(fell && cause && { fell: { tick: fell.tick, of: cause } }) }));
    };
    const kinds = new Map<number, number[]>(); arena.roster.forEach((r, i) => { if (i + 1 < state.actors.length || own.has(i + 1)) { const l = kinds.get(r.type); if (l) l.push(i + 1); else kinds.set(r.type, [i + 1]); } });
    return [story(HERO), ...[...kinds.values()].flatMap(ids => { const all = ids.map(story); return all.length < 4 ? all : [this.group('', all, { who: ids })]; })];
  }
}
