import type { GameIntent } from "./game";

type Direction = { dx: number; dy: number };

/** Extra editor action the page resolves with the published loadout. */
export type InputAction = GameIntent | { kind: "cycleWeapon" };

const STATIONARY: Direction = { dx: 0, dy: 0 };

const KEY_DIRECTIONS: Readonly<Record<string, Direction>> = {
  arrowup: { dx: 0, dy: -1 },
  w: { dx: 0, dy: -1 },
  arrowdown: { dx: 0, dy: 1 },
  s: { dx: 0, dy: 1 },
  arrowleft: { dx: -1, dy: 0 },
  a: { dx: -1, dy: 0 },
  arrowright: { dx: 1, dy: 0 },
  d: { dx: 1, dy: 0 },
};

function isTextTarget(target: EventTarget | null): boolean {
  if (!(target instanceof HTMLElement)) return false;
  const tag = target.tagName;
  return tag === "INPUT" || tag === "TEXTAREA" || tag === "SELECT" || target.isContentEditable;
}

/** Map key transitions to game actions and release held movement on blur.
 * Return a cleanup function that detaches all installed listeners.
 */
export function bindControls(target: Window, emit: (action: InputAction) => void): () => void {
  // Keys are kept in press order so the most recent direction wins.
  let held: string[] = [];
  let sent: Direction = STATIONARY;
  // Attacks travel in the last direction the player moved, so aiming stays predictable.
  let facing: Direction = { dx: 1, dy: 0 };

  const publish = (): void => {
    const latest = held.length > 0 ? KEY_DIRECTIONS[held[held.length - 1]] : undefined;
    const next = latest ?? STATIONARY;
    if (next.dx === sent.dx && next.dy === sent.dy) return;
    sent = { dx: next.dx, dy: next.dy };
    emit({ kind: "setMovement", dx: sent.dx, dy: sent.dy });
  };

  const reset = (): void => {
    held = [];
    publish();
  };

  const onKeyDown = (event: KeyboardEvent): void => {
    if (event.ctrlKey || event.metaKey || event.altKey) return;
    if (isTextTarget(event.target)) return;
    const key = event.key.toLowerCase();
    // A focused button owns Space and Enter, so the shop stays usable from the keyboard
    // instead of attacking or using the exit behind the focused control.
    if ((key === " " || key === "enter") && event.target instanceof HTMLElement &&
        event.target.closest("button") !== null) {
      return;
    }

    const direction = KEY_DIRECTIONS[key];
    if (direction) {
      event.preventDefault();
      if (event.repeat) return;
      facing = direction;
      held = [...held.filter((entry) => entry !== key), key];
      publish();
      return;
    }

    if (key === " " || key === "j") {
      event.preventDefault();
      if (event.repeat) return;
      emit({ kind: "attack", dx: facing.dx, dy: facing.dy });
      return;
    }
    if (key === "1" || key === "2") {
      event.preventDefault();
      if (event.repeat) return;
      emit({ kind: "selectWeapon", slot: Number(key) - 1 });
      return;
    }
    if (key === "q") {
      event.preventDefault();
      if (event.repeat) return;
      emit({ kind: "cycleWeapon" });
      return;
    }
    if (key === "e") {
      // One request per press: the auto-repeat of a held key never asks the engine again, and
      // whether a request is accepted at all is still the published cooldown's decision.
      event.preventDefault();
      if (event.repeat) return;
      emit({ kind: "useAbility" });
      return;
    }
    if (key === "g") {
      // Pick up the floor's drop. Reach, the character restriction and duplicates stay the
      // engine's decisions; the page only forwards the request.
      event.preventDefault();
      if (event.repeat) return;
      emit({ kind: "pickUpLoot" });
      return;
    }
    if (key === "enter" || key === "f") {
      event.preventDefault();
      if (event.repeat) return;
      emit({ kind: "advanceFloor" });
    }
  };

  const onKeyUp = (event: KeyboardEvent): void => {
    const key = event.key.toLowerCase();
    if (!(key in KEY_DIRECTIONS)) return;
    if (!held.includes(key)) return;
    held = held.filter((entry) => entry !== key);
    publish();
  };

  const onBlur = (): void => reset();
  const onVisibilityChange = (): void => {
    if (target.document.visibilityState === "hidden") reset();
  };

  target.addEventListener("keydown", onKeyDown);
  target.addEventListener("keyup", onKeyUp);
  target.addEventListener("blur", onBlur);
  target.document.addEventListener("visibilitychange", onVisibilityChange);

  return () => {
    target.removeEventListener("keydown", onKeyDown);
    target.removeEventListener("keyup", onKeyUp);
    target.removeEventListener("blur", onBlur);
    target.document.removeEventListener("visibilitychange", onVisibilityChange);
    held = [];
  };
}
