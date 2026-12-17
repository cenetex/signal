import { spawn } from 'node:child_process';
import { randomBytes } from 'node:crypto';
import { once } from 'node:events';
import { mkdtemp, rm } from 'node:fs/promises';
import { tmpdir } from 'node:os';
import { join, resolve } from 'node:path';
import test from 'node:test';
import { setTimeout as wait } from 'node:timers/promises';
import {
  createClientIdentity, makeDisposableServerEnv, makeInput, makePubkeyProof,
  makeRegisterPubkey, makeSession, makeSignedAction, reservePort,
} from './ws-backpressure-soak.mjs';

const STATE = 0x03;
const PUBKEY_CHALLENGE = 0x70;
const STATION_MANIFEST = 0x2f;
const ASTEROIDS_Q = 0x68;
const ASTEROIDS8_Q = 0x69;
const SIGNED_ACTION_LAUNCH = 9;

async function fly(port, identity, token, launch) {
  const socket = new WebSocket(`ws://127.0.0.1:${port}/ws`);
  socket.binaryType = 'arraybuffer';
  const started = performance.now();
  let launched = false;
  let position;
  let station = false;
  let firstRock;
  try {
    const ready = new Promise((accept, reject) => {
      socket.onopen = () => {
        socket.send(makeRegisterPubkey(identity));
        socket.send(makeSession(500, token));
      };
      socket.onerror = e => reject(e.error);
      socket.onclose = () => reject(new Error('socket closed before flight'));
      socket.onmessage = ({ data }) => {
        const b = Buffer.from(data);
        if (b[0] === PUBKEY_CHALLENGE) {
          socket.send(makePubkeyProof(identity, token, b.subarray(1)));
        } else if (b[0] === STATE) {
          if (launch && !launched) {
            launched = true;
            socket.send(makeSignedAction(identity, SIGNED_ACTION_LAUNCH,
              Buffer.from([2, 255, 255, 255, 255, 1, 0])));
            const thrust = makeInput({ inputSeq: 0, inputTick: 0 });
            thrust[1] = 1;
            socket.send(thrust);
          }
          if (!(b[22] & 4)) position = [b.readFloatLE(2), b.readFloatLE(6)];
        } else if (b[0] === STATION_MANIFEST) {
          station = true;
          if (!launch && firstRock === undefined)
            reject(new Error('station manifest arrived before nearby rocks'));
        } else if (position && (b[0] === ASTEROIDS_Q || b[0] === ASTEROIDS8_Q)) {
          const small = b[0] === ASTEROIDS8_Q;
          const size = small ? 18 : 19;
          for (let i = small ? 3 : 5; i + 5 <= b.length; i += size) {
            if (!(b[i] & 1)) continue;
            const dx = b.readInt16LE(i + 1) * 4 - position[0];
            const dy = b.readInt16LE(i + 3) * 4 - position[1];
            if (Math.hypot(dx, dy) <= 1204) {
              firstRock ??= Math.round(performance.now() - started);
            }
          }
        }
        if (firstRock !== undefined && station) accept(firstRock);
      };
    });
    return await ready;
  } finally {
    socket.close();
  }
}

test('flight gets nearby asteroids on launch and before station pages on reconnect',
  { timeout: 20000 }, async t => {
    const port = await reservePort();
    const dir = await mkdtemp(join(tmpdir(), 'signal-asteroids-'));
    const child = spawn(resolve(process.argv[2] || 'build/signal_server'), [], {
      env: makeDisposableServerEnv({}, port, dir), cwd: dir, stdio: 'ignore',
    });
    t.after(async () => {
      if (child.kill()) await once(child, 'exit');
      await rm(dir, { recursive: true, force: true });
    });
    for (let retry = 0; ; retry++) {
      try {
        const response = await fetch(`http://127.0.0.1:${port}/health`);
        await response.body.cancel();
        if (response.ok) break;
        throw new Error(`server health returned ${response.status}`);
      } catch (error) {
        if (retry === 50) throw error;
        await wait(100);
      }
    }
    const token = randomBytes(8);
    const identity = createClientIdentity();
    for (const launch of [true, false]) {
      const ms = await fly(port, identity, token, launch);
      t.diagnostic(`${launch ? 'launch' : 'reconnect'} nearby rocks in ${ms} ms`);
    }
  });
