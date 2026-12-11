// What a line of the trace, or of the list of changes, looks like: signs first, words only where they are needed.
import { el, plural } from './dom';
import { Engine, type GameEvent, HERO, Kind, Run } from './engine';
import { sign } from './icons';
import { LEGEND, type Line, Trace } from './trace';
import type { Row } from './tree';

const span = (className: string, ...kids: (Node | string)[]) => el('span', { className }, ...kids), clock = (t: number) => (t / 60).toFixed(2);
const range = (from: number, to: number) => `${+(from / 60).toFixed(1)}–${+(to / 60).toFixed(1)} s`;

/** Several of a kind are one name and a number. */
class Names {
  constructor(private engine: Engine) {}
  one(who: number) { const { arena } = this.engine, lone = who !== HERO && arena.roster.filter(r => r.type === arena.roster[who - 1].type).length === 1; return span('who', who === HERO ? 'Hero' : lone ? arena.types[arena.roster[who - 1].type].name : arena.names[who]); }
  all(who: number[]): HTMLElement[] {
    if (who.length < 3) return who.map(w => this.one(w)); const { arena } = this.engine, kinds = new Map<number, number[]>(); for (const w of new Set(who)) { const k = w === HERO ? -1 : arena.roster[w - 1].type; kinds.set(k, [...kinds.get(k) ?? [], w]); }
    return [...kinds].map(([k, l]) => l.length === 1 || k < 0 ? this.one(l[0]) : span('who', `${arena.types[k].name} ×${l.length}`));
  }
}
/** of: whose colour it has, a or b; by itself it has none. */
const health = (b: { before: number; after: number; full: number }, of = '') => { const p = (n: number) => `${Math.max(0, Math.min(100, n / b.full * 100))}%`, lost = el('i', { className: 'lost' }), left = el('i', {}), box = span(`hp ${of}`, lost, left); lost.style.width = p(Math.max(b.before, b.after)); left.style.width = p(Math.min(b.before, b.after)); return box; };
const number = (n: number, className: string, before = '') => span(`n ${className}`, n ? `${before}${n}` : '');
const badge = (icon: string, n: number, title: string) => { const b = span('badge', sign(icon), n > 1 ? String(n) : ''); b.title = n > 1 ? `${title}: ${n}` : title; return b; };

// --- the trace ------------------------------------------------------------------------------------------------

export class TraceLines {
  private names: Names; private most = { dealt: 1, taken: 1, healed: 1 };
  constructor(private engine: Engine, private run: Run, private trace: Trace) { this.names = new Names(engine); this.scale(trace.byTime); }
  /** The longest bar behind a number is the largest of these. */
  scale(lines: Line[]) { for (const k of ['dealt', 'taken', 'healed'] as const) this.most[k] = Math.max(1, ...lines.map(l => l.sum[k])); }

  private badges(l: Line, most = 6) {
    const s = l.sum, own = new Set(l.events.map(i => this.engine.events(this.run)[i])), out: Node[] = [], mine = (f: (e: GameEvent) => boolean) => [...own].filter(f).length;
    const crits = s.crits - (l.crit ? 1 : 0); if (crits > 0) out.push(badge('crit', crits, 'Critical hits'));
    for (const [k, n] of [...s.given].sort((a, b) => b[1] - a[1])) { const x = this.trace.statuses[k], more = n - mine(e => e.kind === Kind.Apply && e.status === k); if (more > 0) out.push(badge(x.sign, more, `${x.name} given`)); }
    for (const [k, n] of [...s.strikes].sort((a, b) => b[1] - a[1])) { const more = n - mine(e => (e.kind === Kind.Strike || e.kind === Kind.Burst) && e.effect === k); if (more > 0) out.push(badge('bolt', more, this.engine.effectName(this.run, k))); }
    if (s.levels - mine(e => e.kind === Kind.LevelUp || e.kind === Kind.Upgrade) > 0) out.push(badge('level', s.levels, 'Levels and skills')); if (s.weapons - mine(e => e.kind === Kind.Switch) > 0) out.push(badge('swap', s.weapons, 'Weapon changes')); if (s.won && l.kids.length) out.unshift(badge('flag', 1, 'Won')); if (s.lost && !l.tags.includes('death')) out.unshift(badge('skull', 1, 'The hero dies'));
    if (l.section) { const come = l.kids.reduce((n, k) => n + (k.tags.includes('arrive') ? 1 : k.kids.filter(x => x.tags.includes('arrive')).length), 0); if (come) out.unshift(badge(LEGEND.arrive.icon, come, 'Arrive')); }
    return span('badges', ...out.slice(0, most));
  }
  draw = (l: Line): Row => {
    const s = l.sum, heat = (k: 'dealt' | 'taken' | 'healed', before = '') => { const n = number(s[k], k, before); if (s[k] && (l.section || l.fell || l.who[0] === HERO || !l.icon)) n.style.background = `linear-gradient(to left, #d6dee838 ${s[k] / this.most[k] * 100}%, transparent 0)`; return n; };
    const columns = [heat('dealt'), heat('taken', '−'), heat('healed', '+'), span('n kills', ...(s.kills ? [sign('skull'), s.kills > 1 ? String(s.kills) : ''] : []))], said = l.events.length && l.events.length < 4 ? l.events.map(i => this.engine.describe(this.run, i)).join('. ') : '';
    if (l.section) return { classes: 'section', title: `${range(l.tick, l.end!)}: ${s.dealt} damage done, ${s.taken} taken, ${s.healed} healed, ${plural(s.kills, 'kill')}`, cells: [span('when', range(l.tick, l.end!)), span('main', health(l.bar!), span('hero-hp', String(l.bar!.after)), this.badges(l)), ...columns] };
    const main: Node[] = [], fighter = !l.icon || l.icon === 'heart', flat = false;
    if (fighter) {   // one of the fighters, or all of a kind
      main.push(...(l.who.length > 1 ? this.names.all(l.who) : [this.names.one(l.who[0])])); if (l.fell) { const f = span('fell', sign('skull'), clock(l.fell.tick), sign(l.fell.of)); f.title = 'When it died, and of what'; main.push(f); } else if (l.bar) main.push(health(l.bar), span('hero-hp', String(l.bar.after))); main.push(this.badges(l, l.fell ? 3 : 5));
      return { classes: 'fighter', title: l.who.length > 1 ? plural(l.who.length, 'fighter') : this.engine.arena.names[l.who[0]], cells: [span('when', l.who[0] === HERO ? '' : `${(l.tick / 60).toFixed(1)}`), span('main', ...main), ...columns] };
    }
    const who = flat && !l.who.length && l.about && l.about[0] !== HERO ? l.about : l.who;   // on its own, a line has to say whom it is about
    main.push(sign(l.icon)); if (l.label && who.length && !l.dim && l.label !== 'dies') { main.push(span('label', l.label)); if (l.count && l.count > 1) main.push(span('count', `×${l.count}`)); }
    main.push(...this.names.all(who)); if (l.label && (!who.length || l.dim || l.label === 'dies')) { main.push(span('label', l.label)); if (l.count && l.count > 1) main.push(span('count', l.tags.includes('level') ? String(l.count) : `×${l.count}`)); }
    if (l.cause) { const c = span('badge', sign(l.cause)); c.title = 'What it died of'; main.push(c); }
    if (l.dice) { const g = span('gauge'), m = el('i', {}); g.style.background = `linear-gradient(to right, #8a94a7 ${l.dice.needed}%, #39404f 0)`; m.style.left = `${l.dice.rolled}%`; g.append(m); main.push(g, span('roll', `${l.dice.rolled}`, span('', ` of ${l.dice.needed}`))); }
    if (l.bar) main.push(health(l.bar)); if (l.note) main.push(span('note-s', l.note)); main.push(this.badges(l));
    return { classes: `${l.dim ? 'dim' : ''} ${l.bold ? 'bold' : ''}`, title: said || l.label || '', data: { e: l.events.join(' ') }, cells: [span('when', clock(l.tick)), span('main', ...main), ...columns] };
  };
  static head() { return [span('when', ''), span('main', ''), ...([['swords', 'Damage done'], ['claw', 'Damage taken'], ['heal', 'Healed'], ['skull', 'Kills']] as const).map(([i, t]) => { const h = span('n', sign(i, t)); h.title = t; return h; })]; }
}
