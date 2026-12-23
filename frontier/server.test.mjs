import test from 'node:test';
import assert from 'node:assert/strict';
import { once, on } from 'node:events';
import { mkdtemp, readFile, rm, writeFile } from 'node:fs/promises';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { WebSocket } from 'ws';
import { createServer } from './server.mjs';

async function host(t, opts) {
  const server = createServer(opts);
  t.after(() => server.listening && server.shutdown());
  server.listen(0, '127.0.0.1');
  await once(server, 'listening');
  const origin = 'http://127.0.0.1:' + server.address().port;
  return { origin, server, url: origin.replace('http:', 'ws:') + '/crew' };
}

async function connect({ origin, url }, name, token) {
  const ws = new WebSocket(url, { origin });
  const inbox = on(ws, 'message', { signal: AbortSignal.timeout(4000), close: ['close'] });
  const send = cmd => ws.send(JSON.stringify(cmd));
  async function next(type, accept = () => true) {
    for (;;) {
      const packet = await inbox.next();
      assert.ok(!packet.done, 'Socket closed before ' + type);
      const m = JSON.parse(packet.value[0]);
      if (m.type === type && accept(m)) return m;
    }
  }
  await once(ws, 'open');
  send({ type: 'join', name, token });
  return { next, send, close: () => { ws.close(); return once(ws, 'close'); } };
}

test('routes only client assets and rejects foreign WebSocket origins', async t => {
  const app = await host(t);
  for (const path of ['/sim.mjs', '/frontier/sim.mjs?v=1']) {
    const res = await fetch(app.origin + path);
    assert.match(res.headers.get('content-type'), /^text\/javascript/);
    await res.text();
  }
  for (const path of ['/server.mjs', '/frontier/server.mjs', '/saves/frontier.json'])
    assert.equal((await fetch(app.origin + path)).status, 404);
  assert.deepEqual(await (await fetch(app.origin + '/health')).json(), { ok: true });
  const foreign = new WebSocket(app.url, { origin: 'https://elsewhere.invalid' });
  await assert.rejects(once(foreign, 'open'));
});

test('two pilots see the same ship movement, no private tokens, no persistent stuck input', async t => {
  const app = await host(t);
  const a = await connect(app, 'TUG-1');
  const { id, token } = await a.next('welcome');
  const b = await connect(app, 'TUG-2');
  const peer = await b.next('welcome');
  assert.notEqual(id, peer.id);
  const start = await b.next('state');
  assert.equal(start.world.players.length, 2);
  assert.ok(!JSON.stringify(start).includes(token));
  const pilot = m => m.world.players.find(p => p.id === id);
  const cmd = { type: 'input', x: 1, y: 0, seq: 1, action: false, brake: false };
  a.send(cmd);
  const moving = await a.next('state', m => m.ack === 1);
  const observed = await b.next('state', m => m.world.tick === moving.world.tick);
  assert.equal(observed.ack, 0);
  assert.deepEqual(moving.world, observed.world);
  assert.ok(pilot(observed).x > pilot(start).x);
  assert.ok(pilot(observed).thrust);
  await a.next('state', m => !pilot(m).thrust);
  a.send(cmd); // late duplicate
  assert.equal((await a.next('error')).message, 'Invalid controls');
  b.send({ ...cmd, x: 10 });
  assert.equal((await b.next('error')).message, 'Invalid controls');
});

test('rejoin binds the original hull once, expires idle ships and resets acknowledgements', async t => {
  const app = await host(t, { graceMs: 350 });
  const first = await connect(app, 'PIP');
  const { id, token } = await first.next('welcome');
  const duplicate = await connect(app, 'PIP', token);
  assert.equal((await duplicate.next('error')).message, 'Pilot already connected');
  await first.close();
  const second = await connect(app, 'DIFFERENT', token);
  const welcome = await second.next('welcome');
  assert.ok(welcome.resumed);
  assert.equal(welcome.id, id);
  const state = await second.next('state');
  assert.equal(state.ack, 0);
  assert.equal(state.world.players[0].name, 'PIP');
  const watcher = await connect(app, 'WATCH');
  await second.close();
  const empty = await watcher.next('state', m => m.world.players.length === 1);
  assert.equal(empty.world.players[0].name, 'WATCH');
  const late = await connect(app, 'NEW', token);
  assert.notEqual((await late.next('welcome')).id, id);
});

test('an eight-pilot sector reserves a disconnected pilot’s slot for resume', async t => {
  const app = await host(t);
  const first = await connect(app, 'FIRST');
  const { id, token } = await first.next('welcome');
  for (let i = 1; i < 8; i++) {
    const pilot = await connect(app, 'TUG-' + i);
    await pilot.next('welcome');
  }
  await first.close();
  const extra = await connect(app, 'NINTH');
  assert.equal((await extra.next('error')).message, 'Sector full');
  const back = await connect(app, 'FIRST', token);
  assert.equal((await back.next('welcome')).id, id);
  assert.equal((await back.next('state')).world.players.length, 8);
});

test('atomic checkpoint retains the sector and resume identity across restarts', async t => {
  const dir = await mkdtemp(join(tmpdir(), 'signal-frontier-'));
  t.after(() => rm(dir, { recursive: true, force: true }));
  const saveFile = join(dir, 'sector.json');
  await writeFile(saveFile, 'invalid');
  assert.throws(() => createServer({ saveFile }));
  assert.equal(await readFile(saveFile, 'utf8'), 'invalid');
  await rm(saveFile);
  const one = await host(t, { saveFile });
  const pilot = await connect(one, 'ION');
  const { id, token } = await pilot.next('welcome');
  pilot.send({ type: 'input', seq: 1, x: 0, y: 1, brake: false, action: false });
  await pilot.next('state', m => m.ack === 1);
  await one.server.shutdown();
  const raw = await readFile(saveFile, 'utf8');
  assert.ok(!raw.includes(token));
  const two = await host(t, { saveFile });
  const resumed = await connect(two, 'ION', token);
  assert.equal((await resumed.next('welcome')).id, id);
  const state = await resumed.next('state');
  assert.ok(state.world.tick >= JSON.parse(raw).world.tick);
  assert.ok(state.world.players[0].y > 0);
});
