// A minimal RFC 6455 server for the loopback test service: text and binary messages, ping, close, fragments. Not a
// general WebSocket library; it exists so the launcher's own client can be tested against the real ReportHub.
import { createHash } from 'node:crypto';

const GUID = '258EAFA5-E914-47DA-95CA-C5AB0DC85B11';
export const MOST_MESSAGE_BYTES = 256 * 1024;

export const acceptKey = (key) => createHash('sha1').update(key + GUID).digest('base64');

function frame(opcode, payload) {
  const head = payload.length < 126 ? Buffer.from([0x80 | opcode, payload.length])
    : payload.length < 65536 ? Buffer.from([0x80 | opcode, 126, payload.length >> 8, payload.length & 255])
      : Buffer.concat([Buffer.from([0x80 | opcode, 127]), Buffer.alloc(8)]);
  if (payload.length >= 65536) head.writeBigUInt64BE(BigInt(payload.length), 2);
  return Buffer.concat([head, payload]);
}

// Wraps an upgraded socket. `onMessage(data, isBinary)` and `onClose()` are the only callbacks.
export class WebSocketPeer {
  constructor(socket, { onMessage, onClose }) {
    this.socket = socket;
    this.buffer = Buffer.alloc(0);
    this.parts = [];
    this.partOpcode = 0;
    this.closed = false;
    socket.on('data', (data) => this.receive(data));
    socket.on('close', () => this.finish());
    socket.on('error', () => this.finish());
    this.onMessage = onMessage;
    this.onClose = onClose;
  }

  finish() {
    if (this.closed) return;
    this.closed = true;
    this.onClose();
  }

  sendText(text) {
    if (!this.closed) this.socket.write(frame(1, Buffer.from(text, 'utf8')));
  }

  close(code = 1000) {
    if (this.closed) return;
    const payload = Buffer.alloc(2);
    payload.writeUInt16BE(code);
    this.socket.end(frame(8, payload));
    this.finish();
  }

  // Closes without a close frame, as a dropped connection does.
  drop() {
    this.socket.destroy();
    this.finish();
  }

  receive(data) {
    this.buffer = Buffer.concat([this.buffer, data]);
    for (;;) {
      if (this.buffer.length < 2) return;
      const first = this.buffer[0];
      const second = this.buffer[1];
      const masked = (second & 0x80) !== 0;
      let length = second & 0x7f;
      let at = 2;
      if (length === 126) {
        if (this.buffer.length < 4) return;
        length = this.buffer.readUInt16BE(2);
        at = 4;
      } else if (length === 127) {
        if (this.buffer.length < 10) return;
        const big = this.buffer.readBigUInt64BE(2);
        if (big > BigInt(MOST_MESSAGE_BYTES)) { this.close(1009); return; }
        length = Number(big);
        at = 10;
      }
      if (length > MOST_MESSAGE_BYTES || !masked) { this.close(masked ? 1009 : 1002); return; }
      if (this.buffer.length < at + 4 + length) return;
      const mask = this.buffer.subarray(at, at + 4);
      const payload = Buffer.from(this.buffer.subarray(at + 4, at + 4 + length));
      for (let i = 0; i < payload.length; i++) payload[i] ^= mask[i & 3];
      this.buffer = this.buffer.subarray(at + 4 + length);
      this.dispatch(first & 0x0f, (first & 0x80) !== 0, payload);
      if (this.closed) return;
    }
  }

  dispatch(opcode, fin, payload) {
    if (opcode === 8) { this.close(1000); return; }
    if (opcode === 9) { this.socket.write(frame(10, payload)); return; }
    if (opcode === 10) return;
    if (opcode === 1 || opcode === 2) {
      this.partOpcode = opcode;
      this.parts = [payload];
    } else if (opcode === 0) {
      this.parts.push(payload);
    } else {
      this.close(1002);
      return;
    }
    const whole = Buffer.concat(this.parts);
    if (whole.length > MOST_MESSAGE_BYTES) { this.close(1009); return; }
    if (!fin) return;
    this.parts = [];
    this.onMessage(this.partOpcode === 1 ? whole.toString('utf8') : new Uint8Array(whole), this.partOpcode === 2);
  }
}
