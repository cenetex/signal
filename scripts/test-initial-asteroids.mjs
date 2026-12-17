import assert from 'node:assert/strict';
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
  const pendingRocks = [];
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
            const x = b.readFloatLE(2), y = b.readFloatLE(6);
            if (!pendingRocks.some(([rx, ry]) => Math.hypot(rx - x, ry - y) <= 1204))
              return reject(new Error('launch unlocked before nearby rocks'));
            launched = true;
            socket.send(makeSignedAction(identity, SIGNED_ACTION_LAUNCH,
              Buffer.from([2, 255, 255, 255, 255, 1, 0])));
            const thrust = makeInput({ inputSeq: 0, inputTick: 0 });
            thrust[1] = 1;
            socket.send(thrust);
          }
          if (!(b[22] & 4)) {
            position = [b.readFloatLE(2), b.readFloatLE(6)];
            if (!launch && firstRock === undefined) {
              const nearby = pendingRocks.find(([x, y]) =>
                Math.hypot(x - position[0], y - position[1]) <= 1204);
              if (!nearby) return reject(new Error('state arrived before nearby rocks'));
              firstRock = nearby[2];
            }
          }
        } else if (b[0] === STATION_MANIFEST) {
          station = true;
          if (!launch && firstRock === undefined)
            reject(new Error('station manifest arrived before nearby rocks'));
        } else if (b[0] === ASTEROIDS_Q || b[0] === ASTEROIDS8_Q) {
          const small = b[0] === ASTEROIDS8_Q;
          const size = small ? 18 : 19;
          for (let i = small ? 3 : 5; i + 5 <= b.length; i += size) {
            if (!(b[i] & 1)) continue;
            const x = b.readInt16LE(i + 1) * 4;
            const y = b.readInt16LE(i + 3) * 4;
            const ms = Math.round(performance.now() - started);
            if (!position) pendingRocks.push([x, y, ms]);
            else if (Math.hypot(x - position[0], y - position[1]) <= 1204)
              firstRock ??= ms;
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

async function startServer(t, bots = 0) {
  const port = await reservePort();
  const dir = await mkdtemp(join(tmpdir(), 'signal-asteroids-'));
  const env = makeDisposableServerEnv({}, port, dir);
  if (bots) {
    delete env.SIGNAL_WS_BACKPRESSURE_FIXTURE;
    env.SIGNAL_BOT_PLAYERS = String(bots);
  }
  const child = spawn(resolve(process.argv[2] || 'build/signal_server'), [], {
    env, cwd: dir, stdio: 'ignore',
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
  return port;
}

test('flight gets nearby asteroids on launch and before station pages on reconnect',
  { timeout: 20000 }, async t => {
    const port = await startServer(t);
    const token = randomBytes(8);
    const identity = createClientIdentity();
    for (const launch of [true, false]) {
      const ms = await fly(port, identity, token, launch);
      t.diagnostic(`${launch ? 'launch' : 'reconnect'} nearby rocks in ${ms} ms`);
    }
  });

test('full world restores only the proven airborne pilot and bounds the input wait',
  { timeout: 15000 }, async t => {
    const port = await startServer(t, 31);
    const identity = createClientIdentity();
    const token = randomBytes(8);
    await fly(port, identity, token, true);
    await wait(100);

    async function attempt(key, bearer, valid) {
      const socket = new WebSocket(`ws://127.0.0.1:${port}/ws`);
      socket.binaryType = 'arraybuffer';
      const types = [];
      let slot;
      let first;
      let started;
      try {
        await new Promise((accept, reject) => {
          socket.onerror = e => reject(e.error);
          socket.onclose = () => valid ? reject(new Error('rejoin failed')) : accept();
          socket.onmessage = ({ data }) => {
            const b = Buffer.from(data);
            types.push(b[0]);
            if (b[0] === 0x41) {
              socket.send(makeRegisterPubkey(key));
              socket.send(makeSession(500, bearer));
            } else if (b[0] === PUBKEY_CHALLENGE) {
              socket.send(makePubkeyProof(key, bearer, b.subarray(1)));
            } else if (b[0] === 1) {
              slot ??= b[1];
            } else if (b[0] === STATE) {
              if (!valid || b[1] !== slot || (b[22] & 4))
                return reject(new Error('wrong pilot state'));
              const position = b.subarray(2, 10);
              if (!first) {
                first = position;
                started = performance.now();
              } else if (!first.equals(position)) {
                if (performance.now() - started < 400)
                  return reject(new Error('ship moved before client was ready'));
                accept();
              }
            }
          };
        });
        assert.deepEqual(types.slice(0, 3), [0x75, 0x41, PUBKEY_CHALLENGE]);
        assert.equal(slot, valid ? 31 : undefined);
        if (valid) {
          const rocks = types.findIndex(type =>
            type === ASTEROIDS_Q || type === ASTEROIDS8_Q);
          assert.ok(rocks >= 0 && rocks < types.indexOf(STATE));
        }
      } finally {
        socket.close();
      }
    }
    await attempt(createClientIdentity(), token, false);
    await attempt(identity, randomBytes(8), false);
    await attempt(identity, token, true);
  });
