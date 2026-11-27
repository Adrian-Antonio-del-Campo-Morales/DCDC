import type { Snapshot } from "./protocol";

/** Convert a world tile position to canvas coordinates using the given tile dimensions. */
export declare function projectTile(x: number, y: number, width: number, height: number): { x: number; y: number };
/** Draw terrain and actors from coherent views. Blend positions using alpha in [0, 1]. */
export declare function drawWorld(ctx: CanvasRenderingContext2D, views: readonly Snapshot[], alpha: number): void;
