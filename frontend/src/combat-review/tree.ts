// A list of lines that open and close, with columns that stay in place however deep one goes. Lines are only
// built when they are opened, so a fight with thousands of events costs nothing until somebody looks.
import { el } from './dom';

export interface Item<T> { id: string; tick: number; end?: number; kids: T[]; /** A stretch of time rather than a moment. */ section?: boolean }
export interface Row { /** What goes in the columns of the line. */ cells: (Node | string)[]; title: string; classes?: string; data?: Record<string, string> }

export class Tree<T extends Item<T>> {
  private items: T[] = []; private open = new Set<string>(); private auto = ''; private rows = new Map<string, { item: T; li: HTMLElement; row: HTMLElement; up: string | null }>(); private up = new Map<string, T | null>();
  private now = ''; private marked = new Set<string>(); chosen = '';
  /** draw: what a line shows. pick: somebody clicked it. */
  constructor(private root: HTMLElement, private draw: (t: T, open: boolean) => Row, private pick: (t: T) => void, /** Says in words what the chosen line is about. */ private tell = false) {
    root.addEventListener('keydown', e => {
      if (e.code !== 'ArrowDown' && e.code !== 'ArrowUp') return; const all = [...root.querySelectorAll<HTMLElement>('.line-main')], at = all.indexOf(document.activeElement as HTMLElement); if (at < 0) return;
      all[Math.max(0, Math.min(all.length - 1, at + (e.code === 'ArrowDown' ? 1 : -1)))].focus(); e.preventDefault(); e.stopPropagation();
    });
  }
  /** open: which lines to begin with open. */
  show(items: T[], open: Iterable<string> = []) {
    this.items = items; this.open = new Set(open); this.auto = this.now = ''; this.up.clear(); const walk = (l: T[], up: T | null) => { for (const t of l) { this.up.set(t.id, up); walk(t.kids, t); } }; walk(items, null); this.paint();
  }
  openAll(on: boolean) { this.open.clear(); this.auto = ''; if (on) for (const id of this.up.keys()) this.open.add(id); this.paint(); }

  private isOpen(t: T) { return t.kids.length > 0 && (this.open.has(t.id) || this.auto === t.id); }
  private paint() { this.rows.clear(); this.root.replaceChildren(...this.items.map(t => this.build(t, null)), ...(this.items.length ? [] : [el('li', { className: 'note' }, 'Nothing.')])); this.mark(); }
  private build(t: T, up: string | null): HTMLElement {
    const li = el('li'), open = this.isOpen(t), r = this.draw(t, open), main = el('button', { className: 'line-main', title: r.title, onclick: () => { if (!this.isOpen(t)) this.toggle(t); this.pick(t); } }, ...r.cells), fold = el('button', { className: 'fold', disabled: !t.kids.length, onclick: () => this.toggle(t) });
    fold.setAttribute('aria-label', open ? 'Close' : 'Open'); if (t.kids.length) { fold.setAttribute('aria-expanded', String(open)); } else fold.tabIndex = -1;
    for (const k in r.data ?? {}) main.dataset[k] = r.data![k];
    const row = el('div', { className: `line-row ${r.classes ?? ''}` }, fold, main); li.append(row); this.rows.set(t.id, { item: t, li, row, up });
    if (open) li.append(el('ol', {}, ...t.kids.map(k => this.build(k, t.id))));
    return li;
  }
  private again(t: T) { const r = this.rows.get(t.id); if (!r) return; const li = this.build(t, r.up); r.li.replaceWith(li); this.mark(); }
  private toggle(t: T) { if (!t.kids.length) return; const had = (document.activeElement as HTMLElement | null)?.className; if (this.isOpen(t)) { this.open.delete(t.id); if (this.auto === t.id) this.auto = ''; } else this.open.add(t.id); this.again(t); if (had) this.rows.get(t.id)?.row.querySelector<HTMLElement>(`.${had.split(' ')[0]}`)?.focus({ preventScroll: true }); }

  /** Follows the fight: opens the stretch it is in while it plays, and marks the last line that has happened. */
  at(tick: number, playing: boolean) {
    if (playing) { const s = this.items.find(i => i.section && i.tick < tick && (i.end ?? 0) >= tick); if (s && this.auto !== s.id && !this.open.has(s.id)) { const old = this.items.find(i => i.id === this.auto); this.auto = s.id; if (old) this.again(old); this.again(s); } }
    let now = '', when = -1; for (const [id, r] of this.rows) { const t = r.item.tick; if (t <= tick && t > when && (!r.item.section || !this.isOpen(r.item) || t > when) && (r.item.section ? t < tick || !t : true)) { now = id; when = t; } }
    if (now === this.now) return; this.rows.get(this.now)?.row.classList.remove('now'); this.now = now; const r = this.rows.get(now); r?.row.classList.add('now'); if (playing) r?.row.scrollIntoView({ block: 'nearest' });
  }
  /** Opens everything above a line, and goes there. False if it is not in the list. */
  reveal(id: string, marked: Iterable<string> = []): boolean {
    if (!this.up.has(id)) return false; this.chosen = id; this.marked = new Set(marked); let closed = false; for (let t = this.up.get(id); t; t = this.up.get(t.id)) if (!this.isOpen(t)) { this.open.add(t.id); closed = true; }
    if (closed || !this.rows.has(id)) this.paint(); else this.mark(); this.rows.get(id)?.row.scrollIntoView({ block: 'nearest' }); return true;
  }
  private mark() {
    this.root.querySelector('.said')?.remove(); const c = this.rows.get(this.chosen), words = c?.row.querySelector<HTMLElement>('.line-main')!.title; if (this.tell && c && words) c.row.after(el('p', { className: 'said' }, words));
    for (const [id, r] of this.rows) { r.row.classList.toggle('chosen', id === this.chosen); r.row.classList.toggle('cause', id !== this.chosen && this.marked.has(id)); r.row.classList.toggle('now', id === this.now); r.row.querySelector('.line-main')!.setAttribute('aria-current', String(id === this.chosen)); }
  }
}
