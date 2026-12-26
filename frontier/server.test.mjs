import test from 'node:test';
import assert from 'node:assert/strict';
import { once, on } from 'node:events';
import { mkdtemp, readFile, rm, writeFile } from 'node:fs/promises';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { WebSocket } from 'ws';
import { createServer } from './server.mjs';
import { createWorld, addPlayer } from './sim.mjs';
import { createHash } from 'node:crypto';

const digest = token => createHash('sha256').update(token).digest('hex');

async function savePath(t) {
  const dir = await mkdtemp(join(tmpdir(), 'signal-frontier-'));
  t.after(() => rm(dir, { recursive: true, force: true }));
  return join(dir, 'sector.json');
}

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
  const cmd = { type: 'input', turn: -1, thrust: 1, boost: true, park: false, seq: 1, action: false, brake: false };
  a.send(cmd);
  const moving = await a.next('state', m => m.ack === 1);
  const observed = await b.next('state', m => m.world.tick === moving.world.tick);
  assert.equal(observed.ack, 0);
  assert.deepEqual(moving.world, observed.world);
  assert.ok(pilot(observed).x > pilot(start).x);
  assert.ok(pilot(observed).thrust);
  assert.ok(pilot(observed).angle < 0 && pilot(observed).vy < 0);
  assert.ok(pilot(observed).boost);
  assert.equal(pilot(observed).controls.turn,-1);
  await a.next('state', m => !pilot(m).thrust);
  a.send(cmd); // late duplicate
  assert.equal((await a.next('error')).message, 'Invalid controls');
  b.send({ ...cmd, turn: 10 });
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
  const stranger = await connect(app, 'pip');
  const outsider = await stranger.next('welcome');
  assert.notEqual(outsider.id, id);
  assert.equal((await stranger.next('state')).world.players.find(p => p.id === outsider.id).name, 'pip-2');
  const late = await connect(app, 'NEW', token);
  const reclaim = await late.next('welcome');
  assert.ok(reclaim.reclaimed && reclaim.resumed);
  assert.equal(reclaim.id, id);
  assert.equal((await late.next('state')).world.players.find(p => p.id === id).name, 'PIP');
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
  const saveFile = await savePath(t);
  await writeFile(saveFile, 'invalid');
  assert.throws(() => createServer({ saveFile }));
  assert.equal(await readFile(saveFile, 'utf8'), 'invalid');
  await rm(saveFile);
  const one = await host(t, { saveFile });
  const pilot = await connect(one, 'ION');
  const { id, token } = await pilot.next('welcome');
  pilot.send({ type: 'input', seq: 1, turn: 1, thrust: 1, boost: false, park: false, brake: false, action: false });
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

test('v1 migration releases cargo, then restores identity, credits, fit and trust after restart', async t => {
  const saveFile = await savePath(t);
  const world = createWorld();
  delete world.sites;
  delete world.history;
  delete world.chronicleVersion;
  const token = 'before-the-frontier', id = 'founder';
  const player = addPlayer(world, id, 'OAK');
  const bonds = { npc1: { trust: 3, visits: 7 } };
  Object.assign(player, { x: 450, hull: 2, fit: 'winch', credits: 74, bonds, tow: world.rocks[0].id });
  const pilots = [{ key: digest(token), id, lastSeen: 0 }];
  await writeFile(saveFile, JSON.stringify({ version: 1, world, pilots }));
  const app = await host(t, { saveFile });
  const watcher = await connect(app, 'OAK', id); // public ID grants no access
  const { world: released } = await watcher.next('state');
  assert.ok(released.sites.length);
  assert.deepEqual(released.history, []);
  assert.equal(released.players.length, 1);
  assert.notEqual(released.players[0].id, id);
  assert.equal(released.players[0].credits, 0);
  assert.equal(released.players[0].name, 'OAK-2');
  assert.ok(released.rocks.some(a => a.id === player.tow));
  assert.ok(!JSON.stringify(released).includes(digest(token)));
  await app.server.shutdown();
  const saved = await readFile(saveFile, 'utf8');
  assert.ok(!saved.includes(token));
  assert.equal(JSON.parse(saved).dormant.length, 1);
  const next = await host(t, { saveFile });
  const back = await connect(next, 'NEW', token);
  assert.ok((await back.next('welcome')).reclaimed);
  const hull = (await back.next('state')).world.players.find(p => p.id === id);
  assert.equal(hull.name, 'OAK');
  assert.equal(hull.credits, 74);
  assert.equal(hull.fit, 'winch');
  assert.deepEqual(hull.bonds, bonds);
  assert.equal(hull.hull, 100);
  assert.equal(hull.tow, null);
  assert.notEqual(hull.x, 450);
});

test('history is durable, sent once per revision to each pilot and excluded from routine motion', async t => {
  const saveFile = await savePath(t);
  const world = createWorld();
  world.history = [{ id: 1, tick: 0, line: 'OAK restored Cinder.' }];
  world.chronicleVersion = 1;
  // First pilot spawns within survey range. The first tick appends a discovery.
  world.stations[1].online = true;
  Object.assign(world.sites[0], { x: 200, y: 50 });
  await writeFile(saveFile, JSON.stringify({ version: 2, world, pilots: [], dormant: [] }));
  const app = await host(t, { saveFile });
  const first = await connect(app, 'FIRST');
  assert.deepEqual((await first.next('state')).world.history, world.history);
  const discovery = await first.next('state');
  assert.equal(discovery.world.chronicleVersion, 2);
  assert.equal(discovery.world.history.length, 2);
  assert.equal(discovery.world.history[1].siteId, world.sites[0].id);
  const routine = await first.next('state');
  assert.equal(routine.world.chronicleVersion, 2);
  assert.ok(!('history' in routine.world));
  const later = await connect(app, 'SECOND');
  assert.deepEqual((await later.next('state')).world.history, discovery.world.history);
  await app.server.shutdown();
  const saved = JSON.parse(await readFile(saveFile, 'utf8'));
  assert.deepEqual(saved.world.history, discovery.world.history);
  assert.equal(saved.world.sites[0].surveyor, 'FIRST');
});

test('archive evicts the oldest dormant pilot only, retaining identities denied by a full sector', async t => {
  const saveFile = await savePath(t);
  const world = createWorld();
  addPlayer(world, 'recent', 'NEWEST');
  const pilots = [{ key: digest('cadet'), id: 'recent', lastSeen: 0 }];
  const dormant = Array.from({ length: 128 }, (_, i) => ({
    key: digest('former-' + i), id: 'id-' + i, name: 'TUG-' + i, credits: i, fit: null,
  }));
  await writeFile(saveFile, JSON.stringify({ version: 2, world, pilots, dormant }));
  const app = await host(t, { saveFile });
  const first = await connect(app, 'FRESH', 'former-0');
  assert.equal((await first.next('welcome')).resumed, false);
  for (let i = 1; i < 8; i++) await (await connect(app, 'P' + i)).next('welcome');
  const rejected = await connect(app, 'NO SLOT', 'former-1');
  assert.equal((await rejected.next('error')).message, 'Sector full');
  await app.server.shutdown();
  const saved = JSON.parse(await readFile(saveFile, 'utf8'));
  assert.equal(saved.dormant.length, 128);
  assert.equal(saved.dormant[0].id, 'id-1');
  assert.equal(saved.dormant.at(-1).id, 'recent');
});
