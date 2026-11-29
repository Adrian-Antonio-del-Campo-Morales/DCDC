#!/usr/bin/env node
// Replays the two expeditions behind the captured v2 fixtures and checks the entries of
// contracts/expedition-v2.json against what the real engine produces over the wire.
//
//   node engine/tools/capture-expedition.mjs [--host <dcdc_host.exe>] [--content <dir>]
//                                            [--contract <expedition-v2.json>]
//
// The host runs a live 60 Hz simulation, so ticks, revisions, health and actor positions differ
// between runs. The check therefore compares what the engine owns: phase, session, run, floor,
// floor rows, characters, weapons, the capture-time actor ids and the two terminal states (the
// boss leaves the view at victory, the player leaves it at defeat).
//
// `ws` comes from the frontend dev dependencies: run `npm --prefix frontend install` first.
// With --skip-exit the script exits 77 when a prerequisite is missing, which is the code the
// CTest entry declares as a skip.

import { spawn } from "node:child_process";
import { existsSync, readFileSync } from "node:fs";
import { createServer } from "node:net";
import { createRequire } from "node:module";
import path from "node:path";
import { fileURLToPath } from "node:url";

const ROOT = path.resolve(path.dirname(fileURLToPath(import.meta.url)), "..", "..");
const require = createRequire(import.meta.url);

const VICTORY_SEED = 2;
const DEFEAT_SEED = 8;
const MAX_ATTEMPTS = 4;
const SKIP_EXIT_CODE = 77;

const sleep = milliseconds => new Promise(resolve => setTimeout(resolve, milliseconds));

function loadWebSocket() {
  try {
    return require("ws");
  } catch {
    try {
      return require(path.join(ROOT, "frontend", "node_modules", "ws"));
    } catch {
      console.log("skipped: ws is not installed; run `npm --prefix frontend install`");
      process.exit(SKIP_EXIT_CODE);
    }
  }
}

function parseArguments() {
  const options = {
    host: path.join(ROOT, "build", "host-agent", "dcdc_host.exe"),
    content: "data",
    contract: path.join(ROOT, "contracts", "expedition-v2.json"),
  };
  for (let index = 2; index < process.argv.length; index += 1) {
    const flag = process.argv[index];
    const value = process.argv[index + 1];
    if (flag === "--host" && value) {
      options.host = path.resolve(value);
      index += 1;
    } else if (flag === "--content" && value) {
      options.content = value;
      index += 1;
    } else if (flag === "--contract" && value) {
      options.contract = path.resolve(value);
      index += 1;
    } else {
      console.error(`usage: node engine/tools/capture-expedition.mjs ` +
                    `[--host <dcdc_host.exe>] [--content <dir>] [--contract <file>]`);
      process.exit(2);
    }
  }
  return options;
}

// An ephemeral loopback port, released immediately so the host can bind it.
function freePort() {
  return new Promise((resolve, reject) => {
    const server = createServer();
    server.unref();
    server.once("error", reject);
    server.listen(0, "127.0.0.1", () => {
      const { port } = server.address();
      server.close(() => resolve(port));
    });
  });
}

function startHost(options, seed, port) {
  const child = spawn(options.host,
                      ["--content", options.content, "--scenario", "expedition",
                       "--seed", String(seed), "--port", String(port)],
                      { cwd: ROOT, windowsHide: true });
  child.log = "";
  child.stdout.on("data", chunk => { child.log += chunk.toString(); });
  child.stderr.on("data", chunk => { child.log += chunk.toString(); });
  return child;
}

async function waitForListen(child) {
  for (let attempt = 0; attempt < 200; ++attempt) {
    if (child.log.includes("listening on")) return;
    if (child.exitCode !== null) break;
    await sleep(50);
  }
  throw new Error(`the host did not start:\n${child.log}`);
}

// Ordered server messages with promise-based waiting. Messages nobody waits for are recorded
// and otherwise ignored, which keeps the decisions on the freshest snapshot.
class Peer {
  constructor(socket) {
    this.socket = socket;
    this.messages = [];
    this.lastRevision = 0;
    this.lastAck = 0;
    this.waiters = [];
    socket.on("message", raw => this.receive(raw));
  }

  receive(raw) {
    let message;
    try {
      message = JSON.parse(raw.toString());
    } catch {
      return;
    }
    this.messages.push(message);
    if (typeof message.revision === "number" && message.revision > this.lastRevision) {
      this.lastRevision = message.revision;
    }
    if (typeof message.ack === "number" && message.ack > this.lastAck) {
      this.lastAck = message.ack;
    }
    for (let index = 0; index < this.waiters.length; index += 1) {
      if (!this.waiters[index].predicate(message)) continue;
      const waiter = this.waiters.splice(index, 1)[0];
      clearTimeout(waiter.timer);
      waiter.resolve(message);
      return;
    }
  }

  send(message) {
    this.socket.send(JSON.stringify(message));
  }

  expect(predicate, timeoutMs = 5000) {
    return new Promise((resolve, reject) => {
      const waiter = { predicate, resolve, timer: null };
      waiter.timer = setTimeout(() => {
        const index = this.waiters.indexOf(waiter);
        if (index >= 0) this.waiters.splice(index, 1);
        reject(new Error("timeout waiting for a server message"));
      }, timeoutMs);
      this.waiters.push(waiter);
    });
  }

  // The host consumes queued commands at a tick boundary and reports the highest consumed
  // sequence on every publication, so waiting for that ack paces the driver on the engine
  // itself instead of guessing how many ticks a fixed sleep is worth.
  acknowledged(sequence, timeoutMs = 5000) {
    if (this.lastAck >= sequence) return Promise.resolve();
    return this.expect(message => typeof message.ack === "number" && message.ack >= sequence,
                       timeoutMs);
  }

  // The next published tick past `tick`. The host publishes every third completed tick, so this
  // is the engine's own clock rather than a wall-clock delay.
  nextTick(tick, timeoutMs = 5000) {
    return this.expect(message => typeof message.tick === "number" && message.tick > tick,
                       timeoutMs);
  }

  resync(session) {
    const previous = this.lastRevision;
    const pending = this.expect(message => message.type === "snapshot" && message.revision > previous);
    this.send({ type: "resync", session });
    return pending;
  }

  close() {
    this.socket.close();
  }
}

async function connect(port) {
  const WebSocket = loadWebSocket();
  const socket = new WebSocket(`ws://127.0.0.1:${port}/`, "dcdc");
  const peer = new Peer(socket);
  await new Promise((resolve, reject) => {
    socket.once("open", resolve);
    socket.once("error", reject);
  });
  return peer;
}

function walkable(rows, x, y) {
  return y >= 0 && y < rows.length && x >= 0 && x < rows[y].length && rows[y][x] === ".";
}

function neighbours(tile) {
  return [[1, 0], [-1, 0], [0, 1], [0, -1]]
      .map(([dx, dy]) => ({ x: tile.x + dx, y: tile.y + dy }));
}

// Tiles on a cardinal line with the boss, 2 to 5 away: the wand reaches them.
function firingTiles(state, boss) {
  const tiles = [];
  const occupied = new Set(state.entities.filter(actor => actor.id !== state.playerId)
                                            .map(actor => `${actor.x},${actor.y}`));
  for (const [dx, dy] of [[1, 0], [-1, 0], [0, 1], [0, -1]]) {
    for (let step = 2; step <= 5; step += 1) {
      const x = boss.x + dx * step;
      const y = boss.y + dy * step;
      if (!walkable(state.floor.rows, x, y)) break;
      if (!occupied.has(`${x},${y}`)) tiles.push({ x, y });
    }
  }
  return tiles;
}

// The first enemy an attack would hit: the nearest actor on a cardinal ray, with no wall between.
function firstEnemyOnRay(state, me, range) {
  for (const [dx, dy] of [[1, 0], [-1, 0], [0, 1], [0, -1]]) {
    for (let step = 1; step <= range; step += 1) {
      const x = me.x + dx * step;
      const y = me.y + dy * step;
      if (!walkable(state.floor.rows, x, y)) break;
      const enemy = state.entities.find(actor => actor.id !== state.playerId &&
                                                actor.x === x && actor.y === y);
      if (enemy) return { dx, dy, distance: step, enemy };
    }
  }
  return null;
}

// First cardinal step on the shortest path from the player to any goal tile.
function bfsStep(state, goals) {
  const me = state.entities.find(actor => actor.id === state.playerId);
  if (!me || goals.length === 0) return null;
  const blocked = new Set(state.entities.filter(actor => actor.id !== state.playerId)
                                          .map(actor => `${actor.x},${actor.y}`));
  const wanted = new Set(goals.map(goal => `${goal.x},${goal.y}`));
  const seen = new Set([`${me.x},${me.y}`]);
  const directions = [[1, 0], [-1, 0], [0, 1], [0, -1]];
  const queue = [];
  for (const [dx, dy] of directions) {
    const x = me.x + dx;
    const y = me.y + dy;
    const key = `${x},${y}`;
    if (seen.has(key) || blocked.has(key) || !walkable(state.floor.rows, x, y)) continue;
    seen.add(key);
    queue.push({ x, y, first: { dx, dy } });
  }
  while (queue.length > 0) {
    const node = queue.shift();
    if (wanted.has(`${node.x},${node.y}`)) return node.first;
    for (const [dx, dy] of directions) {
      const x = node.x + dx;
      const y = node.y + dy;
      const key = `${x},${y}`;
      if (seen.has(key) || blocked.has(key) || !walkable(state.floor.rows, x, y)) continue;
      seen.add(key);
      queue.push({ x, y, first: node.first });
    }
  }
  return null;
}

// Play one expedition. `victory` fights both bosses; `defeat` clears floor 1 and then stands in
// reach of the floor-2 boss without attacking until the player dies.
async function play(peer, mode) {
  peer.send({ type: "hello", version: 2 });
  let state = await peer.expect(message => message.type === "snapshot");
  const session = state.session;
  let sequence = 1;
  const command = intent => {
    const issued = sequence++;
    peer.send({ type: "command", session, runId: state.runId, seq: issued, intent });
    return issued;
  };

  const selected = peer.expect(message => message.type === "snapshot" && message.phase === "running");
  command({ kind: "selectCharacter", definition: "wanderer" });
  state = await selected;

  for (let iteration = 0; iteration < 900 && state.phase === "running"; iteration += 1) {
    state = await peer.resync(session);
    if (state.phase !== "running") break;

    const from = state;
    if (from.exitAvailable) {
      const advanced = peer.expect(message => message.type === "snapshot" &&
                                              (message.floorId !== from.floorId ||
                                               message.phase !== "running"));
      command({ kind: "advanceFloor" });
      state = await advanced;
      continue;
    }

    const me = from.entities.find(actor => actor.id === from.playerId);
    if (!me) break;
    const boss = from.entities.find(actor => actor.boss);
    const enemies = from.entities.filter(actor => actor.id !== from.playerId);
    const adjacent = enemies.filter(actor => Math.abs(actor.x - me.x) + Math.abs(actor.y - me.y) === 1);
    const aggressive = mode === "victory" || from.floorId === 1;

    if (!aggressive && boss && adjacent.some(actor => actor.boss)) {
      await peer.acknowledged(command({ kind: "setMovement", dx: 0, dy: 0 }));
      continue;
    }
    if (!boss) {
      await peer.nextTick(from.tick);
      continue;
    }

    // Adjacent: melee. The blade kills a sentinel in one hit and the boss in four.
    if (aggressive && adjacent.length > 0) {
      const target = adjacent.find(actor => actor.boss) || adjacent[0];
      if (from.activeWeaponSlot !== 0) command({ kind: "selectWeapon", slot: 0 });
      command({ kind: "setMovement", dx: 0, dy: 0 });
      await peer.acknowledged(
          command({ kind: "attack", dx: target.x - me.x, dy: target.y - me.y }));
      continue;
    }

    // On the way in, soften the boss with the wand.
    if (from.activeWeaponSlot !== 1) command({ kind: "selectWeapon", slot: 1 });
    const ray = aggressive ? firstEnemyOnRay(from, me, 5) : null;
    if (ray && ray.enemy.boss && ray.distance >= 2) {
      command({ kind: "setMovement", dx: 0, dy: 0 });
      await peer.acknowledged(command({ kind: "attack", dx: ray.dx, dy: ray.dy }));
      continue;
    }

    let goals = firingTiles(from, boss);
    let step = bfsStep(from, goals);
    if (!step) {
      goals = neighbours(boss).filter(goal => walkable(from.floor.rows, goal.x, goal.y) &&
          !enemies.some(actor => actor.x === goal.x && actor.y === goal.y));
      step = bfsStep(from, goals);
    }
    if (!step) {
      goals = enemies.flatMap(enemy => neighbours(enemy).filter(goal =>
          walkable(from.floor.rows, goal.x, goal.y) &&
          !enemies.some(other => other.id !== enemy.id && other.x === goal.x && other.y === goal.y)));
      step = bfsStep(from, goals);
    }
    let issued = 0;
    if (step) issued = command({ kind: "setMovement", dx: step.dx, dy: step.dy });
    if (ray && ray.enemy.boss) issued = command({ kind: "attack", dx: ray.dx, dy: ray.dy });
    if (issued > 0) await peer.acknowledged(issued);
    else await peer.nextTick(from.tick);
  }

  return { state, messages: peer.messages };
}

async function runOnce(options, mode, seed) {
  const port = await freePort();
  const host = startHost(options, seed, port);
  let peer = null;
  try {
    await waitForListen(host);
    peer = await connect(port);
    return await play(peer, mode);
  } finally {
    if (peer) peer.close();
    host.kill();
  }
}

// A live run can still end early (the player dies on the way), so retry a few times.
async function runUntil(options, mode, seed, accept) {
  let last = null;
  for (let attempt = 1; attempt <= MAX_ATTEMPTS; attempt += 1) {
    last = await runOnce(options, mode, seed);
    if (accept(last.state)) return last;
    console.log(`  attempt ${attempt} (seed ${seed}) ended in ${last.state.phase} on floor ` +
                `${last.state.floorId}, retrying`);
  }
  return last;
}

function describe(message) {
  return `${message.phase} on floor ${message.floorId} at tick ${message.tick} ` +
         `(revision ${message.revision}, ack ${message.ack})`;
}

function compare(label, expected, actual, issues) {
  if (JSON.stringify(expected) === JSON.stringify(actual)) return;
  issues.push(`${label}: contract ${JSON.stringify(expected)} replay ${JSON.stringify(actual)}`);
}

function compareEntry(name, expected, actual) {
  const issues = [];
  if (!expected) return [`${name}: the contract has no such entry`];
  if (!actual) return [`${name}: the replay produced no such message`];

  compare("type", expected.type, actual.type, issues);
  compare("phase", expected.phase, actual.phase, issues);
  compare("session", expected.session, actual.session, issues);
  compare("runId", expected.runId, actual.runId, issues);
  compare("floorId", expected.floorId, actual.floorId, issues);
  compare("playerId", expected.playerId, actual.playerId, issues);
  compare("characters", expected.characters, actual.characters, issues);
  compare("weapons", expected.weapons, actual.weapons, issues);
  compare("floor.rows", expected.floor && expected.floor.rows,
          actual.floor && actual.floor.rows, issues);
  compare("exitAvailable", expected.exitAvailable, actual.exitAvailable, issues);
  // The ability is derived from the live player, so the defeat view carries null; the countdown
  // is the run's own value and is never zeroed by the terminal phase. A snapshot always carries
  // both keys, so an older entry without them only matches a replay without them.
  compare("ability", expected.ability, actual.ability, issues);
  compare("ticksUntilAbility", expected.ticksUntilAbility, actual.ticksUntilAbility, issues);

  const ids = message => message.entities.map(actor => actor.id).sort((a, b) => a - b);
  const hasPlayer = message => message.entities.some(actor => actor.id === message.playerId);
  const hasBoss = message => message.entities.some(actor => actor.boss);

  if (name === "floorTwo") {
    // The floor change installs the whole spawn list, so the actor ids are deterministic.
    compare("actor ids", ids(expected), ids(actual), issues);
    if (!hasPlayer(actual) || actual.playerHealth <= 0) {
      issues.push("floorTwo: the player is missing or dead after the floor change");
    }
  }
  if (name === "victory") {
    if (hasBoss(actual)) issues.push("victory: the boss is still in the view");
    if (!hasPlayer(actual) || actual.playerHealth <= 0) {
      issues.push("victory: the player is missing or dead");
    }
    const known = new Set([1, 6, 7, 8, 9]);
    for (const id of ids(actual)) {
      if (!known.has(id)) issues.push(`victory: actor ${id} does not belong to this floor`);
    }
  }
  if (name === "defeat") {
    if (actual.playerHealth !== 0) issues.push("defeat: playerHealth is not 0");
    if (hasPlayer(actual)) issues.push("defeat: the player is still in the view");
    if (!hasBoss(actual)) issues.push("defeat: the floor-2 boss was not alive");
  }
  return issues;
}

async function main() {
  const options = parseArguments();
  if (!existsSync(options.host)) {
    console.log(`skipped: ${path.relative(ROOT, options.host)} is not built; ` +
                `build the dcdc_host target first`);
    return SKIP_EXIT_CODE;
  }
  const contract = JSON.parse(readFileSync(options.contract, "utf8"));
  console.log(`contract: ${path.relative(ROOT, options.contract)}`);
  console.log(`host:     ${path.relative(ROOT, options.host)}`);

  const victoryRun = await runUntil(options, "victory", VICTORY_SEED,
                                    state => state.phase === "victory" && state.floorId === 2);
  const doorway = victoryRun.messages.find(message => message.type === "snapshot" &&
                                                       message.floorId === 2 &&
                                                       message.phase === "running");
  const victory = victoryRun.messages.find(message => message.phase === "victory");
  console.log(`victory run (seed ${VICTORY_SEED}): ${doorway ? describe(doorway) : "no floor 2"}, ` +
              `${victory ? describe(victory) : "no victory"}`);

  const defeatRun = await runUntil(options, "defeat", DEFEAT_SEED,
                                   state => state.phase === "defeat" && state.floorId === 2);
  const defeat = defeatRun.messages.find(message => message.phase === "defeat");
  console.log(`defeat run  (seed ${DEFEAT_SEED}): ${defeat ? describe(defeat) : "no defeat"}`);

  const checks = [
    ["floorTwo", contract.floorTwo, doorway],
    ["victory", contract.victory, victory],
    ["defeat", contract.defeat, defeat],
  ];
  let failed = 0;
  for (const [name, expected, actual] of checks) {
    const issues = compareEntry(name, expected, actual);
    if (issues.length === 0) {
      console.log(`  ok   ${name} matches the replay`);
      continue;
    }
    failed += 1;
    console.log(`  FAIL ${name}`);
    for (const issue of issues) console.log(`       ${issue}`);
  }

  if (failed > 0) {
    console.log(`${failed} fixture entr${failed === 1 ? "y does" : "ies do"} not match the engine`);
    return 1;
  }
  console.log("the captured fixtures match the real engine");
  return 0;
}

main().then(code => process.exit(code)).catch(error => {
  console.error(error && error.stack ? error.stack : String(error));
  process.exit(1);
});
