// The enemies that are not goblins, each built from a few balls and lines. The look is named in content/combat.json.
type Point = [number, number];
type RGB = [number, number, number];
interface Kit {
  c: CanvasRenderingContext2D; /** One cell, at this creature's size. */ t: number; time: number; walk: number; flash: number;
  /** 0 to 1 while it draws back for an attack, and a short 1 to 0 as it strikes. */ back: number; strike: number;
  colour: RGB; /** A point: forward, to the side, up. */ spot: (f: number, s: number, z: number) => Point; /** Larger is closer to the viewer. */ near: (f: number, s: number) => number;
  ball: (f: number, s: number, z: number, r: number, col: RGB) => void; rgb: (col: RGB, light?: number, white?: number, alpha?: number) => string;
}
const BONE: RGB = [226, 220, 200], DARK: RGB = [40, 34, 38], FLESH: RGB = [206, 92, 110];

export function parseColour(hex: string): RGB | null { const m = /^#([0-9a-f]{2})([0-9a-f]{2})([0-9a-f]{2})$/i.exec(hex); return m ? [parseInt(m[1], 16), parseInt(m[2], 16), parseInt(m[3], 16)] : null; }

function line(k: Kit, a: Point, b: Point, col: RGB, wide: number, light = 1) { const { c } = k; c.lineCap = 'round'; c.strokeStyle = k.rgb(col, light, k.flash); c.lineWidth = k.t * wide; c.beginPath(); c.moveTo(...a); c.lineTo(...b); c.stroke(); }
function dots(k: Kit, f: number, apart: number, z: number, col: string, r = .026) { for (const s of [-1, 1]) if (k.near(f, apart * s) > .02) { const [x, y] = k.spot(f, apart * s, z); k.c.fillStyle = col; k.c.beginPath(); k.c.arc(x, y, Math.max(.9, k.t * r), 0, 7); k.c.fill(); } }
/** Draws parts from the farthest to the closest. */
function stack(parts: [number, () => void][]) { parts.sort((a, b) => a[0] - b[0]).forEach(p => p[1]()); }

/** Draws a creature, or says that it does not know this look. */
export function drawCreature(look: string, k: Kit): boolean {
  const { spot, near, ball, colour: col } = k, lunge = k.strike * .25 - k.back * .1, step = Math.sin(k.walk * 1.6) * .08;
  const legs = (n: number, r: number, z: number, c: RGB) => { for (const s of [-1, 1]) for (let i = 0; i < n; i++) { const f = (i - (n - 1) / 2) * .2 + lunge * .5, sw = Math.sin(k.walk * 1.8 + i * 2 + s) * .06; line(k, spot(f, s * r * .6, z), spot(f + sw, s * r * 1.35, .02), c, .045); } };
  switch (look) {
    case 'rat': stack([
      [near(-.4, 0), () => { k.c.lineCap = 'round'; k.c.strokeStyle = k.rgb([190, 140, 140], 1, k.flash); k.c.lineWidth = k.t * .045; const a = spot(-.25 + lunge, 0, .15), m = spot(-.5, Math.sin(k.time * .2) * .15, .12), b = spot(-.75, Math.sin(k.time * .2 + 1) * .2, .08); k.c.beginPath(); k.c.moveTo(...a); k.c.quadraticCurveTo(...m, ...b); k.c.stroke(); }],
      [-.02, () => { ball(-.14 + lunge, 0, .2 + Math.abs(step) * .4, .27, col); ball(.06 + lunge, 0, .21, .23, col); }],
      [near(.32, 0) * .6, () => { for (const s of [-1, 1]) ball(.22 + lunge, .13 * s, .36, .08, [170, 130, 130]); ball(.3 + lunge, 0, .23, .16, col); ball(.44 + lunge, 0, .2, .05, [200, 120, 130]); dots(k, .38 + lunge, .07, .29, '#ffdf5a'); }]]); return true;
    case 'mite': stack([[-.5, () => legs(3, .28, .18, DARK)], [0, () => { ball(-.05 + lunge, 0, .22, .3, col); ball(-.1 + lunge, 0, .32, .2, [Math.min(255, col[0] + 28), Math.min(255, col[1] + 28), col[2] + 20]); }], [near(.28, 0), () => { ball(.27 + lunge, 0, .18, .13, DARK); dots(k, .34 + lunge, .06, .22, '#ff8a5a'); }]]); return true;
    case 'stinger': {
      const up = .34 + Math.sin(k.time * .22) * .05, beat = Math.sin(k.time * 1.9) * .14;
      const wing = (s: number) => () => { const [x, y] = spot(-.02 + lunge, .26 * s, up + .2 + beat * s); k.c.fillStyle = 'rgba(225,240,255,.55)'; k.c.beginPath(); k.c.ellipse(x, y, k.t * .22, k.t * .09, s * .5, 0, 7); k.c.fill(); };
      stack([[near(-.4, 0), () => line(k, spot(-.3 + lunge, 0, up - .05), spot(-.42 + lunge * 3.4, 0, up - .26), DARK, .05)], [-.05, () => { ball(-.22 + lunge, 0, up, .2, DARK); ball(-.08 + lunge, 0, up + .02, .21, col); }], [.02, () => ball(.07 + lunge, 0, up + .04, .16, DARK)], [near(.24, 0), () => { ball(.22 + lunge, 0, up + .05, .15, col); dots(k, .3 + lunge, .08, up + .09, '#c22', .035); }], [near(0, .3), wing(1)], [near(0, -.3), wing(-1)]]); return true;
    }
    case 'shell': stack([[-.6, () => legs(2, .32, .14, [70, 84, 80])], [near(.36, 0) * .9, () => { ball(.34 + lunge * 1.3, 0, .22, .15, [122, 140, 110]); dots(k, .43 + lunge * 1.3, .07, .27, '#ffe25c'); }], [0, () => {
      ball(0, 0, .28, .44, col);   // plates over the shell
      k.c.strokeStyle = k.rgb(col, .55, k.flash); k.c.lineWidth = k.t * .035; for (const f of [-.16, .02, .2]) { k.c.beginPath(); for (let i = 0; i <= 8; i++) { const a = -1.2 + i * .3, p = spot(f, Math.sin(a) * .33, .26 + Math.cos(a) * .28); if (i) k.c.lineTo(...p); else k.c.moveTo(...p); } k.c.stroke(); }
    }]]); return true;
    case 'bones': {
      const arm = -1.1 * k.back + 1.5 * k.strike + .5, hand: [number, number] = [Math.cos(arm) * .28, Math.sin(arm) * .28];
      stack([[-.4, () => { for (const s of [-1, 1]) line(k, spot(0, .09 * s, .34), spot(step * 1.4 * s, .1 * s, .02), BONE, .06, .9); }], [0, () => { line(k, spot(0, 0, .32), spot(0, 0, .62), BONE, .07); for (const z of [.42, .5, .58]) line(k, spot(.02, -.12, z), spot(.02, .12, z), BONE, .04, .95); }],
        [.06, () => { ball(.02, 0, .78, .16, BONE); ball(.1, 0, .7, .08, BONE); dots(k, .14, .06, .79, '#231a20', .045); }],
        [near(...hand), () => { line(k, spot(0, .1, .56), spot(hand[0], hand[1], .44), BONE, .05); line(k, spot(hand[0], hand[1], .44), spot(hand[0] * 3.3, hand[1] * 3.3, .56 + k.back * .3), [150, 160, 170], .07); }]]); return true;
    }
    case 'toad': {
      const squat = Math.abs(Math.sin(k.walk)) * .08, light: RGB = [Math.min(255, col[0] + 50), Math.min(255, col[1] + 50), Math.min(255, col[2] + 30)];
      stack([[-.5, () => { for (const s of [-1, 1]) { ball(-.2, .26 * s, .1, .15, col); ball(.2, .24 * s, .06, .09, col); } }], [0, () => { ball(-.02, 0, .26 + squat, .42, col); ball(.14, 0, .18 + squat, .28, light); }],
        [near(.2, 0) * .8 + .02, () => { for (const s of [-1, 1]) { ball(.18, .15 * s, .5 + squat, .1, col); if (near(.25, .15 * s) > 0) { const [x, y] = spot(.25, .15 * s, .52 + squat); k.c.fillStyle = '#ffd23e'; k.c.beginPath(); k.c.arc(x, y, k.t * .05, 0, 7); k.c.fill(); k.c.fillStyle = '#201420'; k.c.beginPath(); k.c.arc(x, y, k.t * .022, 0, 7); k.c.fill(); } } if (k.strike > .05) line(k, spot(.3, 0, .26), spot(.3 + k.strike * .9, 0, .22), [230, 110, 130], .07); }]]); return true;
    }
    case 'spitter': stack([[-.4, () => legs(2, .18, .2, DARK)], [0, () => { ball(-.06, 0, .3, .27, col); ball(-.02, 0, .52 + k.back * .06, .2 + k.back * .05, col); }], [near(.3, 0), () => { line(k, spot(.08, 0, .54), spot(.34 - k.back * .06, 0, .52), col, .17, .8); ball(.36 - k.back * .06, 0, .52, .09, DARK); dots(k, .18, .12, .66, '#d8ff5a'); }]]); return true;
    case 'matriarch-shut': case 'matriarch-open': case 'matriarch': {
      const open = look === 'matriarch-open', breathe = Math.sin(k.time * .07) * .012, shell: RGB = open ? [120, 70, 96] : [96, 104, 124];
      const half = (s: number) => () => { ball(-.06, (open ? .25 : .09) * s, .33, .27, shell); const rib = spot(-.06, (open ? .42 : .26) * s, .46); k.c.fillStyle = k.rgb(shell, 1.35, k.flash); k.c.beginPath(); k.c.arc(rib[0], rib[1], k.t * .03, 0, 7); k.c.fill(); };
      stack([[-.8, () => legs(4, .34, .2, DARK)], [-.01, () => { if (open) { ball(-.02, 0, .32 + breathe, .26, FLESH); ball(.06, 0, .42 + breathe, .14, [240, 150, 150]); } else { ball(-.04, 0, .34 + breathe, .36, shell); k.c.strokeStyle = k.rgb(shell, .5, k.flash); k.c.lineWidth = k.t * .02; k.c.beginPath(); k.c.moveTo(...spot(-.36, 0, .42)); k.c.quadraticCurveTo(...spot(-.04, 0, .86), ...spot(.28, 0, .42)); k.c.stroke(); } }], [near(0, .2) * .9 + .01, half(1)], [near(0, -.2) * .9 + .01, half(-1)],
        [near(.36, 0), () => { ball(.3 + lunge * .7, 0, .22, .14, DARK); for (const s of [-1, 1]) line(k, spot(.36 + lunge * .7, .07 * s, .18), spot(.5 + lunge, .04 * s - k.back * .06 * s, .1), BONE, .03); dots(k, .39 + lunge * .7, .06, .27, open ? '#ffef7a' : '#9fd0ff', .02); dots(k, .36 + lunge * .7, .1, .22, open ? '#ffef7a' : '#9fd0ff', .014); }]]); return true;
    }
  }
  return false;
}
