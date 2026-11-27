/** One session-bound browser socket: versioned handshake, sequenced commands, one resync per
 * mismatch, and reconnection with capped backoff.
 *
 * Payload decoding is injected (game.ts holds the v2 decoder), so this module never learns the
 * game shapes. Status strings reported to the caller are "connecting", "connected",
 * "reconnecting", "disconnected", "error:unsupportedVersion" and "error:invalidMessage".
 */
const RECONNECT_BASE_DELAY_MS = 500;
const RECONNECT_MAX_DELAY_MS = 4_000;
const OPEN = 1;

/** A decoded inbound payload plus the envelope facts the session needs. */
export type Decoded<TMessage> =
  | { kind: "snapshot"; session: number; ack: number; message: TMessage }
  | { kind: "delta"; session: number; message: TMessage }
  | { kind: "error"; code: "unsupportedVersion" | "invalidMessage"; message: TMessage | null };

/** One active browser socket. Bind outbound commands to its session and sequence. */
export class GameConnection<TMessage, TIntent> {
  private readonly decode: (text: string) => Decoded<TMessage>;
  private readonly onMessage: (message: TMessage) => void;
  private readonly onStatus: (status: string) => void;
  private url = "";
  private version = 2;
  private socket: WebSocket | null = null;
  private session: number | null = null;
  private sequence = 1;
  private generation = 0;
  private retry = 0;
  private retryTimer: ReturnType<typeof setTimeout> | null = null;
  private resyncRequested = false;
  private closed = false;

  /** Install the payload decoder and the callbacks for messages and connection status. */
  constructor(
    decode: (text: string) => Decoded<TMessage>,
    onMessage: (message: TMessage) => void,
    onStatus: (status: string) => void,
  ) {
    this.decode = decode;
    this.onMessage = onMessage;
    this.onStatus = onStatus;
  }

  /** Open a socket, supersede the old one and start the handshake for the given version. */
  connect(url: string, version = 2): void {
    this.url = url;
    this.version = version;
    this.closed = false;
    this.retry = 0;
    this.open();
  }

  /** Send an intent for the current run after a session baseline has arrived. */
  sendIntent(runId: number | null, intent: TIntent): void {
    const session = this.session;
    if (session === null || !this.isOpen()) return;
    const sequence = this.sequence;
    this.sequence += 1;
    this.post({ type: "command", session, runId, seq: sequence, intent });
  }

  /** Ask the host for a replacement snapshot in the active session. */
  requestResync(): void {
    const session = this.session;
    if (session === null || !this.isOpen() || this.resyncRequested) return;
    this.resyncRequested = true;
    this.post({ type: "resync", session });
  }

  /** Release the socket and invalidate its outstanding callbacks. */
  close(): void {
    this.closed = true;
    this.clearRetry();
    const socket = this.socket;
    this.socket = null;
    this.session = null;
    this.generation += 1;
    if (socket) {
      try { socket.close(); } catch { /* the socket is already gone */ }
    }
    this.onStatus("disconnected");
  }

  private open(): void {
    this.clearRetry();
    const previous = this.socket;
    this.socket = null;
    this.session = null;
    this.sequence = 1;
    this.resyncRequested = false;
    if (previous) {
      try { previous.close(); } catch { /* the socket is already gone */ }
    }
    this.generation += 1;
    const generation = this.generation;
    this.onStatus(this.retry > 0 ? "reconnecting" : "connecting");
    if (typeof WebSocket === "undefined") {
      this.onStatus("error:invalidMessage");
      return;
    }
    let socket: WebSocket;
    try {
      socket = new WebSocket(this.url, "dcdc");
    } catch {
      this.scheduleReconnect();
      return;
    }
    this.socket = socket;
    socket.addEventListener("open", () => {
      if (generation !== this.generation) return;
      this.retry = 0;
      this.onStatus("connected");
      this.post({ type: "hello", version: this.version });
    });
    socket.addEventListener("message", (event) => {
      if (generation !== this.generation) return;
      this.receive(event.data);
    });
    socket.addEventListener("close", () => {
      if (generation !== this.generation) return;
      this.socket = null;
      this.session = null;
      this.sequence = 1;
      this.resyncRequested = false;
      if (this.closed) return;
      this.onStatus("reconnecting");
      this.scheduleReconnect();
    });
    socket.addEventListener("error", () => {
      // A failing socket reports close next; recovery is handled there.
    });
  }

  private receive(data: unknown): void {
    if (typeof data !== "string") return;
    let decoded: Decoded<TMessage>;
    try {
      decoded = this.decode(data);
    } catch {
      // Malformed payloads never reach the client state.
      return;
    }
    if (decoded.kind === "error") {
      this.onStatus(`error:${decoded.code}`);
      if (decoded.message !== null) this.onMessage(decoded.message);
      return;
    }
    if (this.session !== null && decoded.session < this.session) return;
    if (decoded.kind === "snapshot") {
      if (this.session !== decoded.session) {
        this.session = decoded.session;
        this.sequence = decoded.ack + 1;
      } else {
        this.sequence = Math.max(this.sequence, decoded.ack + 1);
      }
      this.resyncRequested = false;
    } else if (this.session === null) {
      // A delta is only meaningful after a baseline for this socket.
      return;
    }
    this.onMessage(decoded.message);
  }

  private post(message: object): void {
    const socket = this.socket;
    if (!socket) return;
    try {
      socket.send(JSON.stringify(message));
    } catch {
      // A failed send is recovered by the socket close handler.
    }
  }

  private isOpen(): boolean {
    return this.socket !== null && this.socket.readyState === OPEN;
  }

  private scheduleReconnect(): void {
    if (this.closed || this.retryTimer !== null) return;
    const delay = Math.min(RECONNECT_BASE_DELAY_MS * 2 ** this.retry, RECONNECT_MAX_DELAY_MS);
    this.retry += 1;
    this.retryTimer = setTimeout(() => {
      this.retryTimer = null;
      if (!this.closed) this.open();
    }, delay);
  }

  private clearRetry(): void {
    if (this.retryTimer === null) return;
    clearTimeout(this.retryTimer);
    this.retryTimer = null;
  }
}
