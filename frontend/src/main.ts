import { GameConnection } from "./connection";
import { bindControls, type InputAction } from "./input";
import { drawWorld } from "./renderer";
import {
  GameClientState, PROTOCOL_VERSION, decodeGameMessage,
  type GameIntent, type GameMessage, type GameSnapshot,
} from "./game";
import { renderUI } from "./ui";

/** Published views arrive every third tick: 20 updates per second at 60 ticks. */
const PUBLICATION_INTERVAL_MS = 50;

/** Wire the socket, state, controls, HUD, and animation loop to the page.
 * Return a shutdown function that stops drawing, detaches controls, and closes the socket.
 */
export function startClient(page: Document, url: string): () => void {
  const view = page.defaultView;
  if (!view) throw new Error("The client needs a window to run in.");

  const canvas = page.getElementById("world");
  if (!(canvas instanceof view.HTMLCanvasElement)) {
    throw new Error("The page needs a <canvas id=\"world\"> element.");
  }
  const context = canvas.getContext("2d");
  if (!context) throw new Error("The browser could not create a 2D canvas context.");

  const hud = page.getElementById("hud");
  if (!(hud instanceof view.HTMLElement)) {
    throw new Error("The page needs an <aside id=\"hud\"> element.");
  }
  const screen = page.getElementById("screen");
  if (!(screen instanceof view.HTMLElement)) {
    throw new Error("The page needs a <div id=\"screen\"> element.");
  }

  const client = new GameClientState();
  let status = "connecting";
  // Widened on purpose: the v1 fallback below retries with version 1 when a pre-v2 host
  // rejects the handshake.
  let protocolVersion: number = PROTOCOL_VERSION;
  let seenBaseline = false;
  let latestArrival = 0;
  let stopped = false;
  let frame = 0;

  const current = (): GameSnapshot | null => {
    const views = client.views();
    return views.length > 0 ? views[views.length - 1] : null;
  };

  let connection: GameConnection<GameMessage, GameIntent>;

  /** Availability is the engine's: an intent only leaves the page when the published view
   * already allows it. */
  const allowed = (state: GameSnapshot, intent: GameIntent): boolean => {
    if (intent.kind === "selectCharacter") return state.phase === "selection";
    if (intent.kind === "returnToSelection") return state.phase === "victory" || state.phase === "defeat";
    if (state.phase !== "running") return false;
    switch (intent.kind) {
      case "setMovement":
        return true;
      case "attack":
        return state.weapons.length > 0 && state.ticksUntilAttack === 0;
      case "selectWeapon":
        return state.weapons.some((weapon) => weapon.slot === intent.slot && weapon.slot !== state.activeWeaponSlot);
      case "buyOffer":
        // Availability only: whether the player can pay, and whether the purchase lands, is the
        // engine's answer, so nothing is spent optimistically on this side.
        return (state.shopOffers ?? []).some((offer) => offer.id === intent.offer);
      case "advanceFloor":
        return state.exitAvailable;
      case "useAbility":
        // Targeting, damage and the cooldown stay in the engine; this only declines a request
        // the published view already says would be ignored.
        return state.ability != null && (state.ticksUntilAbility ?? 0) === 0;
      case "pickUpLoot": {
        // Only a request from the drop's tile; whether the character may wear it is the
        // engine's catalogue rule and stays there.
        const loot = state.loot ?? null;
        const me = state.entities.find((actor) => actor.id === state.playerId) ?? null;
        return loot !== null && me !== null && me.x === loot.x && me.y === loot.y;
      }
    }
  };

  const send = (intent: GameIntent): void => {
    const state = current();
    if (!state || !allowed(state, intent)) return;
    connection.sendIntent(intent.kind === "selectCharacter" ? null : state.runId, intent);
  };

  const handleAction = (action: InputAction): void => {
    if (action.kind !== "cycleWeapon") {
      send(action);
      return;
    }
    const state = current();
    if (!state || state.weapons.length < 2) return;
    const index = state.weapons.findIndex((weapon) => weapon.slot === state.activeWeaponSlot);
    const next = state.weapons[(index + 1) % state.weapons.length];
    if (next && next.slot !== state.activeWeaponSlot) send({ kind: "selectWeapon", slot: next.slot });
  };

  const render = (): void => renderUI(hud, screen, current(), status, send);

  const handleMessage = (message: GameMessage): void => {
    if (message.type === "snapshot") {
      client.replace(message);
      seenBaseline = true;
      latestArrival = view.performance.now();
    } else {
      const outcome = client.update(message);
      if (outcome === "requestResync") connection.requestResync();
      else if (outcome === "applied") latestArrival = view.performance.now();
    }
    render();
  };

  const handleStatus = (next: string): void => {
    status = next;
    // Older fixture hosts speak only v1. Accept it once, before any
    // baseline, so the same page can be pointed at either host during the transition.
    if (next === "error:unsupportedVersion" && !seenBaseline && protocolVersion !== 1) {
      protocolVersion = 1;
      connection.connect(url, 1);
      return;
    }
    render();
  };

  connection = new GameConnection<GameMessage, GameIntent>(decodeGameMessage, handleMessage, handleStatus);

  const releaseControls = bindControls(view, handleAction);

  const animate = (): void => {
    if (stopped) return;
    frame = view.requestAnimationFrame(animate);
    const views = client.views();
    const alpha = latestArrival === 0
      ? 1
      : (view.performance.now() - latestArrival) / PUBLICATION_INTERVAL_MS;
    drawWorld(context, views, alpha);
  };

  render();
  connection.connect(url, protocolVersion);
  frame = view.requestAnimationFrame(animate);

  return () => {
    if (stopped) return;
    stopped = true;
    view.cancelAnimationFrame(frame);
    releaseControls();
    connection.close();
  };
}
