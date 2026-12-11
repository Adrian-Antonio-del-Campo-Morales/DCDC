import type { GameActor, GameSnapshot, Projectile } from "./game";
import { labelFor, playerOf } from "./game";
import type { CampaignSignals } from "./campaign";
import { campaignStatusIcon } from "./campaign-icons";
import { drawCreature, parseColour } from "./campaign-creatures";
import { campaignLooks } from "./campaign-looks";

/** Isometric canvas dimensions in CSS pixels. A tile is a 2:1 diamond. */
const TILE_WIDTH = 64;
const TILE_HEIGHT = 32;
const WALL_HEIGHT = 20;
const MAX_DEVICE_PIXEL_RATIO = 2;
/** Camera easing per frame toward the player. */
const CAMERA_EASING = 0.22;
const EDGE_MARGIN = 96;

const BACKDROP_TOP = "#111a27";
const BACKDROP_BOTTOM = "#05080d";
const FLOOR_LIGHT = "#2a3648";
const FLOOR_DARK = "#2f3d51";
const FLOOR_EDGE = "#3d4f68";
const WALL_TOP = "#57647a";
const WALL_LEFT = "#3d4757";
const WALL_RIGHT = "#2b323d";
const PLAYER_COLOR = "#63d2ff";
const ENEMY_COLOR = "#ff7a6b";
const BOSS_COLOR = "#f2c14e";
const EXIT_OPEN = "#3fd8b0";
const EXIT_CLOSED = "#5d6a78";
const LOOT_COMMON = "#e4d7a7";
const LOOT_RARE = "#c9a6ff";
const PROJECTILE_COLOR = "#ff5ce1";
const PROJECTILE_TELEGRAPH = "rgba(255, 92, 225, 0.45)";
const SHADOW_COLOR = "rgba(0, 0, 0, 0.35)";
const TEXT_COLOR = "#dbe7f3";
const MUTED_COLOR = "#8194ab";

type Point = { x: number; y: number };
type Cell = { x: number; y: number; solid: boolean; exit: boolean; center: Point };
type Sprite = { actor: GameActor; center: Point };
type Standing = { depth: number; order: number; id: number; paint: () => void };

type Camera = { floorId: number | null; x: number; y: number };
const cameras = new WeakMap<HTMLCanvasElement, Camera>();

/** Convert a world tile position to canvas coordinates using the given tile dimensions. */
export function projectTile(x: number, y: number, width: number, height: number): { x: number; y: number } {
  return {
    x: (x - y) * (width / 2),
    y: (x + y) * (height / 2),
  };
}

function clampUnit(value: number): number {
  if (!Number.isFinite(value)) return 1;
  return Math.min(1, Math.max(0, value));
}

/** Centre of a tile in projected world space, before the camera offset. */
function tileCenter(x: number, y: number): Point {
  const projected = projectTile(x, y, TILE_WIDTH, TILE_HEIGHT);
  return { x: projected.x, y: projected.y + TILE_HEIGHT / 2 };
}

export function pointerAim(canvas: HTMLCanvasElement, player: Point, clientX: number, clientY: number): Point {
  const camera = cameras.get(canvas);
  const box = canvas.getBoundingClientRect();
  const origin = tileCenter(player.x, player.y);
  const x = (clientX - box.left - box.width / 2 + (camera?.x ?? origin.x) - origin.x) / TILE_WIDTH;
  const y = (clientY - box.top - box.height / 2 + (camera?.y ?? origin.y) - origin.y) / TILE_HEIGHT;
  const dx = x + y, dy = y - x;
  return Math.abs(dx) >= Math.abs(dy) ? { x: Math.sign(dx), y: 0 } : { x: 0, y: Math.sign(dy) };
}

function diamondPath(ctx: CanvasRenderingContext2D, center: Point, width: number, height: number): void {
  const halfWidth = width / 2;
  const halfHeight = height / 2;
  ctx.beginPath();
  ctx.moveTo(center.x, center.y - halfHeight);
  ctx.lineTo(center.x + halfWidth, center.y);
  ctx.lineTo(center.x, center.y + halfHeight);
  ctx.lineTo(center.x - halfWidth, center.y);
  ctx.closePath();
}

function roundedRectPath(ctx: CanvasRenderingContext2D, x: number, y: number, width: number, height: number, radius: number): void {
  const r = Math.min(radius, width / 2, height / 2);
  ctx.beginPath();
  ctx.moveTo(x + r, y);
  ctx.lineTo(x + width - r, y);
  ctx.quadraticCurveTo(x + width, y, x + width, y + r);
  ctx.lineTo(x + width, y + height - r);
  ctx.quadraticCurveTo(x + width, y + height, x + width - r, y + height);
  ctx.lineTo(x + r, y + height);
  ctx.quadraticCurveTo(x, y + height, x, y + height - r);
  ctx.lineTo(x, y + r);
  ctx.quadraticCurveTo(x, y, x + r, y);
  ctx.closePath();
}

function paintBackdrop(ctx: CanvasRenderingContext2D, width: number, height: number): void {
  const gradient = ctx.createLinearGradient(0, 0, 0, height);
  gradient.addColorStop(0, BACKDROP_TOP);
  gradient.addColorStop(1, BACKDROP_BOTTOM);
  ctx.fillStyle = gradient;
  ctx.fillRect(0, 0, width, height);
}

function drawMessage(ctx: CanvasRenderingContext2D, width: number, height: number, text: string): void {
  ctx.fillStyle = MUTED_COLOR;
  ctx.font = "500 15px system-ui, -apple-system, Segoe UI, sans-serif";
  ctx.textAlign = "center";
  ctx.textBaseline = "middle";
  ctx.fillText(text, width / 2, height / 2);
}

function resizeCanvas(canvas: HTMLCanvasElement, dpr: number): { width: number; height: number } {
  // clientWidth is the CSS size the layout gave the canvas; dpr only scales the backing store.
  const width = Math.max(1, canvas.clientWidth);
  const height = Math.max(1, canvas.clientHeight);
  const pixelWidth = Math.round(width * dpr);
  const pixelHeight = Math.round(height * dpr);
  if (canvas.width !== pixelWidth) canvas.width = pixelWidth;
  if (canvas.height !== pixelHeight) canvas.height = pixelHeight;
  return { width, height };
}

function clampAxis(value: number, min: number, max: number, viewport: number): number {
  if (max - min <= viewport - EDGE_MARGIN * 2) return (min + max) / 2;
  const half = viewport / 2;
  return Math.min(Math.max(value, min + half - EDGE_MARGIN), max - half + EDGE_MARGIN);
}

/** Follow the player, snap on a new floor, and keep the viewport near the floor bounds. */
function updateCamera(canvas: HTMLCanvasElement, floorId: number | null, target: Point,
                      cells: readonly Cell[], width: number, height: number): Point {
  let camera = cameras.get(canvas);
  if (!camera || camera.floorId !== floorId) {
    camera = { floorId, x: target.x, y: target.y };
    cameras.set(canvas, camera);
  }
  camera.x += (target.x - camera.x) * CAMERA_EASING;
  camera.y += (target.y - camera.y) * CAMERA_EASING;

  let minX = Number.POSITIVE_INFINITY;
  let maxX = Number.NEGATIVE_INFINITY;
  let minY = Number.POSITIVE_INFINITY;
  let maxY = Number.NEGATIVE_INFINITY;
  for (const cell of cells) {
    minX = Math.min(minX, cell.center.x - TILE_WIDTH / 2);
    maxX = Math.max(maxX, cell.center.x + TILE_WIDTH / 2);
    minY = Math.min(minY, cell.center.y - TILE_HEIGHT / 2);
    maxY = Math.max(maxY, cell.center.y + TILE_HEIGHT / 2);
  }
  camera.x = clampAxis(camera.x, minX, maxX, width);
  camera.y = clampAxis(camera.y, minY, maxY, height);
  return { x: camera.x, y: camera.y };
}

function drawFloorTile(ctx: CanvasRenderingContext2D, cell: Cell, offset: Point): void {
  const center = { x: cell.center.x + offset.x, y: cell.center.y + offset.y };
  diamondPath(ctx, center, TILE_WIDTH, TILE_HEIGHT);
  ctx.fillStyle = (cell.x + cell.y) % 2 === 0 ? FLOOR_LIGHT : FLOOR_DARK;
  ctx.fill();
  ctx.strokeStyle = FLOOR_EDGE;
  ctx.lineWidth = 1;
  ctx.stroke();
}

function drawWall(ctx: CanvasRenderingContext2D, center: Point): void {
  const halfWidth = TILE_WIDTH / 2;
  const halfHeight = TILE_HEIGHT / 2;

  ctx.beginPath();
  ctx.moveTo(center.x - halfWidth, center.y - WALL_HEIGHT);
  ctx.lineTo(center.x, center.y + halfHeight - WALL_HEIGHT);
  ctx.lineTo(center.x, center.y + halfHeight);
  ctx.lineTo(center.x - halfWidth, center.y);
  ctx.closePath();
  ctx.fillStyle = WALL_LEFT;
  ctx.fill();

  ctx.beginPath();
  ctx.moveTo(center.x + halfWidth, center.y - WALL_HEIGHT);
  ctx.lineTo(center.x, center.y + halfHeight - WALL_HEIGHT);
  ctx.lineTo(center.x, center.y + halfHeight);
  ctx.lineTo(center.x + halfWidth, center.y);
  ctx.closePath();
  ctx.fillStyle = WALL_RIGHT;
  ctx.fill();

  diamondPath(ctx, { x: center.x, y: center.y - WALL_HEIGHT }, TILE_WIDTH, TILE_HEIGHT);
  ctx.fillStyle = WALL_TOP;
  ctx.fill();
  ctx.strokeStyle = FLOOR_EDGE;
  ctx.lineWidth = 1;
  ctx.stroke();
}

/** The floor's one drop: a small diamond whose colour is the published rarity tier. The
 *  renderer never picks a tier itself; it only paints the string the engine sent.
 */
function drawLoot(ctx: CanvasRenderingContext2D, center: Point, rarity: string): void {
  const color = rarity === "rare" ? LOOT_RARE : LOOT_COMMON;
  ctx.save();
  diamondPath(ctx, center, TILE_WIDTH * 0.5, TILE_HEIGHT * 0.5);
  ctx.globalAlpha = 0.18;
  ctx.fillStyle = color;
  ctx.fill();
  ctx.restore();
  diamondPath(ctx, center, TILE_WIDTH * 0.38, TILE_HEIGHT * 0.38);
  ctx.strokeStyle = color;
  ctx.lineWidth = 2;
  ctx.stroke();
  diamondPath(ctx, { x: center.x, y: center.y - 10 }, TILE_WIDTH * 0.2, TILE_HEIGHT * 0.2);
  ctx.fillStyle = color;
  ctx.fill();
}

// One travelling enemy shot. The position is the engine's tile, so the renderer never
// integrates motion. A telegraphed shot draws its aim line and a ring during the wind-up; once
// moving it becomes a small bright bolt with a short trail.
function drawProjectile(ctx: CanvasRenderingContext2D, center: Point, projectile: Projectile): void {
  const telegraphing = projectile.telegraphTicks > 0;
  if (telegraphing) {
    const end = {
      x: center.x + ((projectile.dx - projectile.dy) * TILE_WIDTH / 2) * 3,
      y: center.y + ((projectile.dx + projectile.dy) * TILE_HEIGHT / 2) * 3,
    };
    ctx.save();
    ctx.setLineDash([4, 5]);
    ctx.strokeStyle = PROJECTILE_TELEGRAPH;
    ctx.lineWidth = 2;
    ctx.beginPath();
    ctx.moveTo(center.x, center.y);
    ctx.lineTo(end.x, end.y);
    ctx.stroke();
    ctx.setLineDash([]);
    ctx.beginPath();
    ctx.arc(center.x, center.y, 9, 0, Math.PI * 2);
    ctx.strokeStyle = PROJECTILE_TELEGRAPH;
    ctx.stroke();
    ctx.restore();
  }

  // A short trail opposite the fixed direction makes the travel legible without predicting it.
  ctx.beginPath();
  ctx.moveTo(center.x - projectile.dx * 12, center.y - projectile.dy * 8);
  ctx.lineTo(center.x, center.y);
  ctx.strokeStyle = PROJECTILE_TELEGRAPH;
  ctx.lineWidth = 3;
  ctx.stroke();

  ctx.save();
  ctx.shadowColor = PROJECTILE_COLOR;
  ctx.shadowBlur = 10;
  ctx.beginPath();
  ctx.arc(center.x, center.y, telegraphing ? 4 : 5, 0, Math.PI * 2);
  ctx.fillStyle = PROJECTILE_COLOR;
  ctx.fill();
  ctx.restore();
}

function drawExit(ctx: CanvasRenderingContext2D, center: Point, open: boolean): void {
  const color = open ? EXIT_OPEN : EXIT_CLOSED;
  // One tint per state, reused by the floor glow and by the gate.
  const tint = open ? "63, 216, 176" : "93, 106, 120";
  diamondPath(ctx, center, TILE_WIDTH - 12, TILE_HEIGHT - 6);
  ctx.fillStyle = `rgba(${tint}, ${open ? 0.35 : 0.25})`;
  ctx.fill();
  ctx.strokeStyle = color;
  ctx.lineWidth = 2;
  ctx.stroke();

  // A small gate standing on the tile.
  roundedRectPath(ctx, center.x - 11, center.y - 30, 22, 30, 10);
  ctx.fillStyle = `rgba(${tint}, ${open ? 0.55 : 0.45})`;
  ctx.fill();
  ctx.strokeStyle = color;
  ctx.stroke();

  ctx.font = "700 10px system-ui, -apple-system, Segoe UI, sans-serif";
  ctx.textAlign = "center";
  ctx.textBaseline = "alphabetic";
  ctx.fillStyle = color;
  ctx.fillText(open ? "EXIT" : "SEALED", center.x, center.y - 36);
}

function drawHealthBadge(ctx: CanvasRenderingContext2D, center: Point, text: string, color: string): void {
  ctx.font = "700 10px system-ui, -apple-system, Segoe UI, sans-serif";
  ctx.textAlign = "center";
  ctx.textBaseline = "middle";
  const width = Math.max(18, ctx.measureText(text).width + 10);
  roundedRectPath(ctx, center.x - width / 2, center.y - 7, width, 14, 7);
  ctx.fillStyle = "rgba(5, 8, 13, 0.8)";
  ctx.fill();
  ctx.strokeStyle = color;
  ctx.lineWidth = 1;
  ctx.stroke();
  ctx.fillStyle = TEXT_COLOR;
  ctx.fillText(text, center.x, center.y + 0.5);
}

function drawActor(ctx: CanvasRenderingContext2D, sprite: Sprite, isPlayer: boolean, boss: boolean): void {
  const { actor, center } = sprite;
  const scale = boss ? 1.35 : 1;
  const bodyTop = center.y - 34 * scale;

  ctx.beginPath();
  ctx.ellipse(center.x, center.y, 18 * scale, 8 * scale, 0, 0, Math.PI * 2);
  ctx.fillStyle = SHADOW_COLOR;
  ctx.fill();

  const color = isPlayer ? PLAYER_COLOR : boss ? BOSS_COLOR : ENEMY_COLOR;
  ctx.fillStyle = color;
  ctx.strokeStyle = "rgba(6, 10, 16, 0.85)";
  ctx.lineWidth = 2;

  roundedRectPath(ctx, center.x - 9 * scale, bodyTop + 12 * scale, 18 * scale, 20 * scale, 6);
  ctx.fill();
  ctx.stroke();

  ctx.beginPath();
  ctx.arc(center.x, bodyTop + 5 * scale, 7 * scale, 0, Math.PI * 2);
  ctx.fill();
  ctx.stroke();

  if (boss) {
    // Crown so the boss reads differently from a regular enemy at a glance.
    ctx.beginPath();
    ctx.moveTo(center.x - 9, bodyTop - 12);
    ctx.lineTo(center.x - 4, bodyTop - 19);
    ctx.lineTo(center.x, bodyTop - 12);
    ctx.lineTo(center.x + 4, bodyTop - 19);
    ctx.lineTo(center.x + 9, bodyTop - 12);
    ctx.closePath();
    ctx.fillStyle = BOSS_COLOR;
    ctx.fill();
  } else if (isPlayer) {
    ctx.beginPath();
    ctx.moveTo(center.x, bodyTop - 18);
    ctx.lineTo(center.x + 6, bodyTop - 8);
    ctx.lineTo(center.x - 6, bodyTop - 8);
    ctx.closePath();
    ctx.fillStyle = color;
    ctx.fill();
  }

  if (boss) {
    ctx.font = "700 11px system-ui, -apple-system, Segoe UI, sans-serif";
    ctx.textAlign = "center";
    ctx.textBaseline = "alphabetic";
    ctx.fillStyle = BOSS_COLOR;
    ctx.fillText(`${labelFor(actor.definition)} · ${actor.hp}`, center.x, bodyTop - 26);
  } else if (!isPlayer) {
    drawHealthBadge(ctx, { x: center.x, y: bodyTop - 16 }, String(actor.hp), ENEMY_COLOR);
  }
}

function interpolateActors(previous: GameSnapshot | null, latest: GameSnapshot, alpha: number): GameActor[] {
  if (!previous) return latest.entities;
  const before = new Map<number, GameActor>();
  for (const actor of previous.entities) before.set(actor.id, actor);
  return latest.entities.map((actor) => {
    const source = before.get(actor.id);
    if (!source) return actor;
    return {
      ...actor,
      x: source.x + (actor.x - source.x) * alpha,
      y: source.y + (actor.y - source.y) * alpha,
    };
  });
}

/** Draw terrain and actors from coherent views. Blend positions using alpha in [0, 1]. */
export function drawWorld(ctx: CanvasRenderingContext2D, views: readonly GameSnapshot[], alpha: number,
                          frameSignals?: CampaignSignals, focused: readonly number[] = []): void {
  const canvas = ctx.canvas;
  const windowRef = canvas.ownerDocument?.defaultView ?? null;
  const dpr = Math.min(windowRef?.devicePixelRatio || 1, MAX_DEVICE_PIXEL_RATIO);
  const { width, height } = resizeCanvas(canvas, dpr);

  ctx.setTransform(dpr, 0, 0, dpr, 0, 0);
  ctx.clearRect(0, 0, width, height);
  paintBackdrop(ctx, width, height);

  const latest = views[views.length - 1];
  if (!latest) {
    drawMessage(ctx, width, height, "Waiting for the engine…");
    return;
  }
  const signals = frameSignals ?? (latest.campaign && "statuses" in latest.campaign ? latest.campaign : undefined);
  const floor = latest.floor;
  if (!floor) {
    // The screen overlay explains the selection and end phases; the canvas stays empty.
    if (latest.phase === "selection") return;
    drawMessage(ctx, width, height, "Waiting for the floor…");
    return;
  }

  const cells: Cell[] = [];
  for (const [y, row] of floor.rows.entries()) {
    for (let x = 0; x < row.length; x += 1) {
      const tile = row.charAt(x);
      cells.push({ x, y, solid: tile === "#", exit: tile === "E" || tile === ">", center: tileCenter(x, y) });
    }
  }

  const previous = views.length > 1 ? views[views.length - 2] : null;
  const t = clampUnit(alpha);
  const actors = interpolateActors(previous, latest, t);

  const player = playerOf(latest);
  // Without a player entity the camera centres on the middle of the published floor.
  const highlighted = actors.filter(actor => focused.includes(actor.id));
  const focus = highlighted.length
    ? { x: highlighted.reduce((sum, actor) => sum + actor.x, 0) / highlighted.length,
        y: highlighted.reduce((sum, actor) => sum + actor.y, 0) / highlighted.length }
    : player
    ? { x: player.x, y: player.y }
    : { x: (floor.rows[0].length - 1) / 2, y: (floor.rows.length - 1) / 2 };
  const camera = updateCamera(canvas, latest.floorId, tileCenter(focus.x, focus.y), cells, width, height);
  const offset = { x: width / 2 - camera.x, y: height / 2 - camera.y };

  const visible = (point: Point): boolean =>
    point.x + offset.x > -TILE_WIDTH && point.x + offset.x < width + TILE_WIDTH
    && point.y + offset.y > -TILE_HEIGHT * 4 && point.y + offset.y < height + TILE_HEIGHT * 4;

  const onScreen = cells.filter((cell) => visible(cell.center));
  for (const cell of onScreen) drawFloorTile(ctx, cell, offset);

  if (signals) {
    for (const windup of signals.windups) {
      for (let distance = 1; distance <= windup.reach; distance += 1) {
        const x = windup.x + windup.dx * distance, y = windup.y + windup.dy * distance;
        const tile = floor.rows[y]?.[x];
        if (!tile || tile === "#") break;
        const center = tileCenter(x, y);
        if (!visible(center)) continue;
        diamondPath(ctx, { x: center.x + offset.x, y: center.y + offset.y },
          TILE_WIDTH - 3, TILE_HEIGHT - 2);
        ctx.fillStyle = windup.actor === latest.playerId ? "#74c5ff87" : windup.left < 10 ? "#ff725496" : "#ff9b545c";
        ctx.strokeStyle = "#ffb06d";
        ctx.fill();
        ctx.stroke();
      }
    }
  }

  if (latest.campaign && "rewardNear" in latest.campaign && latest.campaign.rewards.length > 0) {
    const reward = tileCenter(latest.campaign.rewardX, latest.campaign.rewardY);
    drawLoot(ctx, { x: reward.x + offset.x, y: reward.y + offset.y }, "rare");
  }
  const standing: Standing[] = [];
  for (const cell of onScreen) {
    if (cell.solid) {
      standing.push({
        depth: cell.x + cell.y + 0.9,
        order: 0,
        id: 0,
        paint: () => drawWall(ctx, { x: cell.center.x + offset.x, y: cell.center.y + offset.y }),
      });
    }
    if (cell.exit) {
      // Above adjacent walls: the gate is an objective marker, not decor to be hidden.
      standing.push({
        depth: cell.x + cell.y + 0.4,
        order: 3,
        id: 0,
        paint: () => drawExit(ctx, { x: cell.center.x + offset.x, y: cell.center.y + offset.y }, latest.exitAvailable),
      });
    }
  }

  if (latest.campaign && "portal" in latest.campaign && latest.campaign.portal) {
    const portal = tileCenter(latest.campaign.portal.x, latest.campaign.portal.y);
    if (visible(portal)) standing.push({
      depth: latest.campaign.portal.x + latest.campaign.portal.y + 0.4,
      order: 1, id: 0,
      paint: () => {
        const x = portal.x + offset.x, y = portal.y + offset.y - 13;
        const glow = ctx.createRadialGradient(x, y, 2, x, y, 28);
        glow.addColorStop(0, "#dbafffbb");
        glow.addColorStop(1, "#7b42df00");
        ctx.fillStyle = glow;
        ctx.fillRect(x - 29, y - 29, 58, 58);
        ctx.beginPath();
        ctx.ellipse(x, y, 13, 23, 0, 0, Math.PI * 2);
        ctx.strokeStyle = "#c49bff";
        ctx.lineWidth = 2;
        ctx.stroke();
      },
    });
  }

  if (latest.loot) {
    const drop = latest.loot;
    const anchor = tileCenter(drop.x, drop.y);
    if (visible(anchor)) {
      standing.push({
        depth: drop.x + drop.y + 0.45,
        order: 1,
        id: 0,
        paint: () => drawLoot(ctx, { x: offset.x + anchor.x, y: offset.y + anchor.y }, drop.rarity),
      });
    }
  }

  for (const actor of actors) {
    const anchor = tileCenter(actor.x, actor.y);
    if (!visible(anchor)) continue;
    const center = { x: offset.x + anchor.x, y: offset.y + anchor.y };
    const isPlayer = actor.id === latest.playerId;
    standing.push({
      depth: actor.x + actor.y + 0.5,
      order: 2,
      id: actor.id,
      paint: () => {
        const art = signals ? campaignLooks[actor.definition] : undefined;
        const form = signals?.forms.find(candidate => candidate.actor === actor.id);
        const artName = form?.name === "shell open" ? "matriarch-open" :
          form?.name === "shell shut" ? "matriarch-shut" : art?.[0];
        let drawn = false;
        if (art && artName) {
          ctx.save();
          const scale = actor.boss ? 50 : 34;
          const sign = player && player.x + player.y < actor.x + actor.y ? -1 : 1;
          const spot = (f: number, s: number, z: number): [number, number] =>
            [center.x + (f * sign - s) * scale, center.y + ((f * sign + s) * .40 - z) * scale];
          const rgb = (colour: [number, number, number], light = 1, white = 0, alpha = 1) =>
            `rgba(${colour.map(n => Math.min(255, n * light + white * 45)).join(",")},${alpha})`;
          drawn = drawCreature(artName, {
            c: ctx, t: scale, time: latest.tick, walk: latest.tick / 8, flash: 0,
            back: signals?.windups.some(windup => windup.actor === actor.id) ? .65 : 0,
            strike: 0, colour: parseColour(art[1]) ?? [170, 140, 120],
            spot, near: (f, s) => f * sign + s,
            ball: (f, s, z, radius, colour) => {
              const [x, y] = spot(f, s, z);
              ctx.fillStyle = rgb(colour);
              ctx.beginPath();
              ctx.arc(x, y, radius * scale, 0, Math.PI * 2);
              ctx.fill();
            },
            rgb,
          });
          ctx.restore();
          if (drawn) drawHealthBadge(ctx, center, String(actor.hp), "#e8d1b3");
        }
        if (!drawn) drawActor(ctx, { actor, center }, isPlayer, actor.boss === true);
        if (!signals) return;
        const effects = new Map<string, { color: string; count: number }>();
        for (const status of signals.statuses) {
          if (status.actor !== actor.id) continue;
          effects.set(status.name, {
            color: status.color, count: status.count + (effects.get(status.name)?.count ?? 0),
          });
        }
        let x = center.x - effects.size * 8 / 2;
        for (const [name, status] of effects) {
          const icon = campaignStatusIcon(name);
          ctx.save();
          ctx.fillStyle = status.color;
          if (icon) {
            ctx.translate(x, center.y - 42);
            ctx.scale(.42, .42);
            ctx.fill(icon);
          }
          ctx.restore();
          if (status.count > 1) {
            ctx.fillStyle = "#fff";
            ctx.font = "bold 9px system-ui";
            ctx.fillText(String(status.count), x + 7, center.y - 33);
          }
          x += 16;
        }
        if (form) {
          ctx.save();
          ctx.textAlign = "center";
          ctx.font = "bold 11px system-ui";
          ctx.strokeStyle = "#111926";
          ctx.lineWidth = 3;
          ctx.strokeText(form.name, center.x, center.y - 48);
          ctx.fillStyle = form.armor > 0 ? "#ffc77d" : "#9de1e0";
          ctx.fillText(form.name, center.x, center.y - 48);
          ctx.restore();
        }
      },
    });
  }

  // Shots draw above actors on the same tile, so a telegraph is never hidden by its shooter.
  for (const projectile of latest.projectiles ?? []) {
    const anchor = tileCenter(projectile.x, projectile.y);
    if (!visible(anchor)) continue;
    standing.push({
      depth: projectile.x + projectile.y + 0.55,
      order: 3,
      id: projectile.id,
      paint: () => drawProjectile(ctx, { x: offset.x + anchor.x, y: offset.y + anchor.y }, projectile),
    });
  }

  // Depth order with stable tie-breaks keeps nearby actors and walls readable.
  standing.sort((a, b) => a.depth - b.depth || a.order - b.order || a.id - b.id);
  for (const entry of standing) entry.paint();
  for (const actor of highlighted) {
    const at = tileCenter(actor.x, actor.y);
    diamondPath(ctx, { x: at.x + offset.x, y: at.y + offset.y }, TILE_WIDTH, TILE_HEIGHT);
    ctx.strokeStyle = "#ffda8b";
    ctx.lineWidth = 2;
    ctx.stroke();
  }
  for (const strike of signals?.strikes ?? []) {
    const from = tileCenter(strike.x, strike.y);
    const to = tileCenter(strike.x + strike.dx, strike.y + strike.dy);
    ctx.save();
    ctx.globalAlpha = strike.left / 8;
    ctx.strokeStyle = "#b9e8ff";
    ctx.lineWidth = 3;
    ctx.beginPath();
    ctx.moveTo(from.x + offset.x, from.y + offset.y - 14);
    ctx.quadraticCurveTo((from.x + to.x) / 2 + offset.x, (from.y + to.y) / 2 + offset.y - 30,
      to.x + offset.x, to.y + offset.y - 6);
    ctx.stroke();
    ctx.restore();
  }
}
