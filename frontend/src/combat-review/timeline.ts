// The whole fight at a glance. Drag to move through it. If the replay ever differs, it shows from where.
// A few fighters get a line of health each. Against a crowd there is one for the hero's health, one
// for all the healing so far, one for how many enemies are about, and one for the upgrades.
import { Engine, HERO, Kind, Run, seconds } from './engine';

const NS = 'http://www.w3.org/2000/svg', LEFT = 82, RIGHT = 14, TOP = 20;
const make = (tag: string, attrs: Record<string, string | number>, text = '') => { const e = document.createElementNS(NS, tag); for (const k in attrs) e.setAttribute(k, String(attrs[k])); e.textContent = text; return e; };

type Step = { tick: number; value: number };
interface Lane { name: string; tall: number; start: number; full: number; steps: (run: Run) => Step[] }

export class Timeline {
  private observer: ResizeObserver;
  private width = 0; private ticks = 1; private head?: SVGElement; private draw = () => {};
  constructor(private svg: SVGSVGElement, private engine: Engine, private seek: (tick: number) => void) {
    const to = (e: PointerEvent) => this.seek(Math.max(0, Math.min(this.ticks, Math.round((e.clientX - svg.getBoundingClientRect().left - LEFT) / (this.width - LEFT - RIGHT) * this.ticks))));
    svg.addEventListener('pointerdown', e => { svg.setPointerCapture(e.pointerId); to(e); });
    svg.addEventListener('pointermove', e => { if (svg.hasPointerCapture(e.pointerId)) to(e); });
    this.observer = new ResizeObserver(() => { if (svg.clientWidth && svg.clientWidth !== this.width) this.draw(); });
    this.observer.observe(svg);
  }
  dispose() { this.observer.disconnect(); }
  private x(tick: number) { return LEFT + tick / this.ticks * (this.width - LEFT - RIGHT); }

  private lanes(other: Run): Lane[] {
    const { engine } = this, { names, types, roster, boss } = engine.arena, full = (who: number) => types[who === HERO ? 0 : roster[who - 1].type].hp;
    const health = (who: number, name: string, tall: number): Lane => ({ name, tall,
      start: engine.actor(Run.Original, 0, who).hp, full: full(who), steps: run => engine.health(run, who) });
    if (names.length <= 5) return names.map((n, i) => health(i, n, 23));
    const healed = (run: Run) => { let sum = 0; return engine.events(run).filter(e => e.kind === Kind.Heal && e.after > e.before).map(e => ({ tick: e.tick, value: sum += e.after - e.before })); };
    const waiting = engine.state(Run.Original, 0).actors.filter(actor => actor.x !== null).length - 1 - engine.events(Run.Original).filter(e => e.kind === Kind.Spawn && !e.tick).length;   // those who were there before he came in
    const about = (run: Run) => { let n = waiting; return engine.events(run).filter(e => e.kind === Kind.Spawn || (e.kind === Kind.Death && e.target !== HERO)).map(e => ({ tick: e.tick, value: n += e.kind === Kind.Spawn ? 1 : -1 })); };
    const most = (f: (run: Run) => Step[]) => Math.max(1, ...[Run.Original, other].flatMap(f).map(s => s.value));
    return [health(HERO, 'Health', 42), ...(boss ? [health(boss, 'Boss', 30)] : []), { name: 'Healed', tall: 34, start: 0, full: most(healed), steps: healed }, { name: 'Enemies', tall: 24, start: waiting, full: Math.max(waiting, most(about)), steps: about }];
  }

  /** When each skill went up a level, told apart by run where the two differ. */
  private upgrades(other: Run) {
    const list = (run: Run) => this.engine.events(run).filter(e => e.kind === Kind.Upgrade).map(e => ({ tick: e.tick, name: this.engine.effectName(run, e.effect), level: e.value }));
    const a = list(Run.Original), b = list(other), same = (x: typeof a[0], y: typeof a[0]) => x.tick === y.tick && x.name === y.name && x.level === y.level;
    return [...a.map(u => ({ ...u, who: b.some(v => same(u, v)) ? 'both' : 'original' })), ...b.filter(v => !a.some(u => same(u, v))).map(v => ({ ...v, who: 'rerun' }))].sort((x, y) => x.tick - y.tick);
  }

  show() {
    this.draw = () => {
      const other = Run.Replay, { svg, engine } = this; this.width = svg.clientWidth || 800; this.ticks = Math.max(1, engine.ticks(Run.Original), engine.ticks(Run.Replay));
      const lanes = this.lanes(other), upgrades = this.upgrades(other), high = upgrades.length ? 19 : 0, bottom = TOP + high + lanes.reduce((n, l) => n + l.tall, 0), tall = bottom + 18;
      svg.setAttribute('viewBox', `0 0 ${this.width} ${tall}`); svg.style.height = `${tall}px`; svg.replaceChildren();
      const every = this.ticks > 3600 * 2 ? 1800 : this.ticks > 1200 ? 600 : 60;
      for (let t = 0; t <= this.ticks; t += every) svg.append(make('text', { class: 'time', x: this.x(t), y: bottom + 14 }, every > 60 ? `${t / 60} s` : `${t / 60}`));
      let y0 = TOP + high, free = 0;
      if (high) svg.append(make('text', { class: 'name', x: 0, y: TOP + 13 }, 'Upgrades'));
      for (const u of upgrades) {
        const x = this.x(u.tick); svg.append(make('line', { class: `upgrade ${u.who}`, x1: x, x2: x, y1: TOP + 2, y2: bottom }));
        if (x < free) continue;   // no room for its name beside the one before
        const label = make('text', { class: `upgrade-text ${u.who}`, x: x + 4, y: TOP + 13 }, `${u.name} ${u.level}`) as SVGTextElement; svg.append(label); free = x + 8 + (label.getComputedTextLength?.() ?? 90);
      }
      for (const lane of lanes) {
        y0 += lane.tall; const base = y0 - 4, high = lane.tall - 9, at = (v: number) => (base - high * v / lane.full).toFixed(1);
        svg.append(make('text', { class: 'name', x: 0, y: base - high / 2 + 4 }, lane.name), make('line', { class: 'base', x1: LEFT, x2: this.width - RIGHT, y1: base, y2: base }));
        // One line while both runs agree, two from the first step that differs.
        const a = lane.steps(Run.Original), b = lane.steps(other); let n = 0; while (n < a.length && n < b.length && a[n].tick === b[n].tick && a[n].value === b[n].value) n++;
        const split = Math.min(a[n]?.tick ?? this.ticks, b[n]?.tick ?? this.ticks), before = n ? a[n - 1].value : lane.start;
        const line = (from: number, value: number, list: Step[], to: number) => `M${this.x(from)} ${at(value)}` + list.map(s => `H${this.x(s.tick).toFixed(1)}V${at(s.value)}`).join('') + `H${this.x(to)}`;
        svg.append(make('path', { class: 'hp both', d: line(0, lane.start, a.slice(0, n), split) }));
        if (n < a.length || n < b.length) svg.append(make('path', { class: 'hp original', d: line(split, before, a.slice(n), this.ticks) }), make('path', { class: 'hp rerun', d: line(split, before, b.slice(n), this.ticks) }));
      }
      // Its key moments: blows on the hero as long as they were hard, deaths, and healing.
      const all = engine.events(other), hardest = Math.max(1, ...all.filter(e => e.kind === Kind.Hit && e.target === HERO).map(e => e.before - e.after)); svg.append(make('text', { class: 'name', x: 0, y: 13 }, 'Key moments'));
      for (const e of all) { const x = this.x(e.tick); if (e.kind === Kind.Hit && e.target === HERO) svg.append(make('line', { class: 'mark taken', x1: x, x2: x, y1: 15 - 12 * (e.before - e.after) / hardest, y2: 15 })); if (e.kind === Kind.Death) svg.append(make('circle', { class: 'mark fell', cx: x, cy: 4, r: 2.5 })); if (e.kind === Kind.Heal && e.after > e.before) svg.append(make('line', { class: 'mark heal', x1: x, x2: x, y1: 15, y2: 19 })); }
      this.head = make('line', { class: 'head', x1: 0, x2: 0, y1: 0, y2: bottom + 2 }); svg.append(this.head); this.at(this.now);
    };
    this.draw();
  }
  private now = 0;
  at(tick: number) {
    this.now = tick; const x = this.x(tick).toFixed(1); this.head?.setAttribute('x1', x); this.head?.setAttribute('x2', x);
    this.svg.setAttribute('aria-valuenow', String(Math.round(tick))); this.svg.setAttribute('aria-valuemax', String(this.ticks)); this.svg.setAttribute('aria-valuetext', `${seconds(tick)}, tick ${Math.round(tick)}`);
  }
}
