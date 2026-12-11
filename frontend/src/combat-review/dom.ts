export const $ = <T extends Element = HTMLElement>(s: string, in_: ParentNode = document) => in_.querySelector<T>(s)!;
export function el<K extends keyof HTMLElementTagNameMap>(tag: K, props: Partial<HTMLElementTagNameMap[K]> = {}, ...kids: (Node | string)[]): HTMLElementTagNameMap[K] { const e = document.createElement(tag); Object.assign(e, props); e.append(...kids); return e; }
export const plural = (n: number, one: string, many = one + 's') => `${n} ${n === 1 ? one : many}`;
export const svg = (tag: string, attrs: Record<string, string | number> = {}): SVGElement => { const e = document.createElementNS('http://www.w3.org/2000/svg', tag); for (const k in attrs) e.setAttribute(k, String(attrs[k])); return e; };
export const esc = (s: string) => s.replace(/[&<>"]/g, c => `&#${c.charCodeAt(0)};`);
