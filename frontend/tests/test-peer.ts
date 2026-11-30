import { WebSocketServer, type WebSocket } from "ws";
import type { GameActor, GameClientMessage, GameDelta, GameView, Projectile } from "../src/game";
import { HostSim, dispatch } from "./host-sim";

/** WebSocket transport over the scripted expedition simulation.
 *
 * Every message the browser sends is kept in `received`, and the tests can push their own
 * deltas (including a stale one) or drop the socket to reproduce exact situations.
 */

type CommandMessage = Extract<GameClientMessage, { type: "command" }>;
type MovementIntent = Extract<CommandMessage["intent"], { kind: "setMovement" }>;

export type PeerView = GameView & {
  session: number;
  revision: number;
  ack: number;
};

export class TestPeer {
  private readonly server: WebSocketServer;
  private socket: WebSocket | null = null;
  readonly received: GameClientMessage[] = [];
  readonly sim = new HostSim();
  readonly port: number;

  private constructor(server: WebSocketServer, port: number) {
    this.server = server;
    this.port = port;
    this.sim.send = (message) => this.send(message);
    server.on("connection", (socket) => this.attach(socket));
  }

  static async start(): Promise<TestPeer> {
    const server = new WebSocketServer({ host: "127.0.0.1", port: 0 });
    await new Promise<void>((resolve, reject) => {
      server.once("listening", () => resolve());
      server.once("error", reject);
    });
    const address = server.address();
    const port = typeof address === "object" && address !== null ? address.port : 0;
    return new TestPeer(server, port);
  }

  get currentSession(): number {
    return this.sim.session;
  }

  get currentTick(): number {
    return this.sim.tick;
  }

  get currentRevision(): number {
    return this.sim.revision;
  }

  view(): PeerView {
    return { ...this.sim.view(), session: this.sim.session, revision: this.sim.revision, ack: this.sim.ack };
  }

  commands(): CommandMessage[] {
    return this.received.filter((message): message is CommandMessage => message.type === "command");
  }

  movementIntents(): MovementIntent[] {
    return this.commands()
      .map((command) => command.intent)
      .filter((intent): intent is MovementIntent => intent.kind === "setMovement");
  }

  resyncCount(): number {
    return this.received.filter((message) => message.type === "resync").length;
  }

  clearReceived(): void {
    this.received.length = 0;
  }

  /** Full baseline for the current state, as the host does on hello and resync. */
  sendSnapshot(): void {
    this.sim.publishSnapshot();
  }

  /** A full baseline that carries live travelling shots, used to exercise the additive v2
   * field and the Canvas renderer without teaching the scripted host projectile rules. */
  sendSnapshotWithProjectiles(projectiles: Projectile[]): void {
    const snapshot = this.sim.snapshot();
    this.send({ ...snapshot, revision: snapshot.revision + 1, projectiles });
  }

  /** Delta against the last sent revision; upserts also update the peer's own view. */
  sendDelta(upsert: GameActor[], remove: number[] = []): void {
    this.sim.upsert(upsert, remove);
    this.sim.publishDelta(upsert, remove);
  }

  /** Delta built on an out-of-date base: the client must keep its view and resync once. */
  sendStaleDelta(actor: GameActor): void {
    const delta: GameDelta = {
      type: "delta",
      session: this.sim.session,
      runId: this.sim.runId,
      floorId: this.sim.floorId,
      tick: this.sim.tick + 5,
      revision: this.sim.revision + 1,
      ack: this.sim.ack,
      baseRevision: Math.max(1, this.sim.revision - 2),
      upsert: [{ ...actor }],
      remove: [],
      view: null,
    };
    this.send(delta);
  }

  hurtPlayer(amount: number): void {
    this.sim.hurtPlayer(amount);
  }

  /** Drop the live socket without a close handshake, as a transport interruption would. */
  terminate(): void {
    this.socket?.terminate();
  }

  async close(): Promise<void> {
    for (const client of this.server.clients) client.terminate();
    await new Promise<void>((resolve) => this.server.close(() => resolve()));
  }

  private attach(socket: WebSocket): void {
    this.socket = socket;
    socket.on("message", (data) => this.handle(String(data)));
    socket.on("close", () => {
      if (this.socket === socket) this.socket = null;
    });
    socket.on("error", () => undefined);
  }

  private handle(raw: string): void {
    let message: GameClientMessage;
    try {
      message = JSON.parse(raw) as GameClientMessage;
    } catch {
      return;
    }
    this.received.push(message);
    if (dispatch(this.sim, message) === "unsupported") {
      this.send({ type: "error", code: "unsupportedVersion" });
      this.socket?.close();
    }
  }

  private send(message: object): void {
    const socket = this.socket;
    if (!socket || socket.readyState !== 1) return;
    socket.send(JSON.stringify(message));
  }
}
