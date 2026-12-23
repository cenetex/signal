// One authoritative sector. The browser and server share only the simulation.
import { offlinePage } from './offline.mjs';
import { createServer as httpServer } from 'node:http';
import { createHash, randomBytes } from 'node:crypto';
import { readFileSync } from 'node:fs';
import { mkdir, readFile, rename, writeFile } from 'node:fs/promises';
import { dirname } from 'node:path';
import { pathToFileURL } from 'node:url';
import { WebSocket, WebSocketServer } from 'ws';
import { DT, createWorld, addPlayer, removePlayer, step } from './sim.mjs';

const MAX_PILOTS = 8;
const FRAME_MS = DT * 1000;
const assets = new Map([
  ['index.html', 'text/html'], ['styles.css', 'text/css'],
  ...['game', 'sim', 'paint', 'audio'].map(name => [name + '.mjs', 'text/javascript']),
]);
const digest = token => createHash('sha256').update(token).digest('hex');

function load(saveFile, graceMs) {
  const sessions = new Map();
  if (saveFile) {
    let raw;
    try { raw = readFileSync(saveFile, 'utf8'); }
    catch (err) { if (err.code !== 'ENOENT') throw err; }
    if (raw !== undefined) {
      // A corrupt save must never get silently overwritten by a fresh sector.
      const { version, world, pilots } = JSON.parse(raw);
      if (version !== 1 || !Number.isSafeInteger(world?.tick) ||
          !['players', 'stations', 'rocks', 'npcs', 'events'].every(k => Array.isArray(world[k])) ||
          !Array.isArray(pilots) || pilots.length !== world.players.length) {
        throw new Error('Invalid frontier save');
      }
      for (const { key, id, lastSeen } of pilots) {
        if (!world.players.some(p => p.id === id) || sessions.has(key) || !Number.isFinite(lastSeen))
          throw new Error('Invalid saved pilot');
        sessions.set(key, { id, until: lastSeen + graceMs });
      }
      return { world, sessions };
    }
  }
  return { world: createWorld(), sessions };
}

function validInput(m, previous) {
  return m?.type === 'input' && Number.isSafeInteger(m.seq) && m.seq > previous &&
    Number.isFinite(m.x) && Number.isFinite(m.y) && Math.abs(m.x) <= 1 && Math.abs(m.y) <= 1 &&
    typeof m.action === 'boolean' && typeof m.brake === 'boolean' &&
    (m.fit === undefined || m.fit === 'winch' || m.fit === 'shield');
}

export function createServer({ saveFile = null, graceMs = 45000 } = {}) {
  const { world, sessions } = load(saveFile, graceMs);
  const sockets = new WebSocketServer({ noServer: true, maxPayload: 512, perMessageDeflate: false });
  const server = httpServer(async (req, res) => {
    res.setHeader('Cache-Control', 'no-store');
    res.setHeader('X-Content-Type-Options', 'nosniff');
    const path = req.url.split('?')[0];
    if (req.method !== 'GET' && req.method !== 'HEAD') return res.writeHead(405).end();
    if (path === '/health') return res.writeHead(200, {'Content-Type':'application/json'}).end('{"ok":true}');
    if (path === '/frontier') return res.writeHead(308, { Location: '/frontier/' }).end();
    const file = path.replace(/^\/(?:frontier\/)?/, '') || 'index.html';
    if (file === 'solo.html') {
      res.setHeader('Content-Disposition', 'attachment; filename="Signal-Frontier.html"');
      return res.writeHead(200, {'Content-Type':'text/html;charset=utf-8'}).end(offlinePage());
    }
    if (!assets.has(file)) return res.writeHead(404).end();
    try {
      const buffer = await readFile(new URL(file, import.meta.url));
      res.writeHead(200, { 'Content-Type': assets.get(file) + '; charset=utf-8' }).end(buffer);
    } catch { res.writeHead(404).end(); }
  });
  server.on('upgrade', (req, socket, head) => {
    const host = req.headers.host;
    const origin = req.headers.origin;
    if (req.url !== '/crew' || !host || (origin !== 'http://' + host && origin !== 'https://' + host) ||
        sockets.clients.size >= MAX_PILOTS * 2) return socket.destroy();
    sockets.handleUpgrade(req, socket, head, ws => sockets.emit('connection', ws));
  });

  let dirty = false;
  let writing = Promise.resolve();
  function checkpoint() {
    if (!saveFile || !dirty) return;
    const pilots = Array.from(sessions, ([key, s]) => ({
      key, id: s.id, lastSeen: s.ws ? Date.now() : s.until - graceMs,
    }));
    // Copy at the tick boundary. Never expose resume tokens in state packets.
    const data = JSON.stringify({ version: 1, world, pilots });
    dirty = false;
    writing = writing.catch(() => {}).then(async () => {
      await mkdir(dirname(saveFile), { recursive: true });
      await writeFile(saveFile + '.tmp', data, { mode: 0o600, flush: true });
      await rename(saveFile + '.tmp', saveFile);
    });
    writing.catch(err => {
      dirty = true;
      console.error('Frontier checkpoint failed', err);
    });
  }

  function expire() {
    for (const [key, s] of sessions) {
      if (s.ws || s.until > Date.now()) continue;
      removePlayer(world, s.id);
      sessions.delete(key);
      dirty = true;
    }
  }

  function snapshot(s, json) {
    if (s.ws?.readyState === WebSocket.OPEN && s.ws.bufferedAmount < 128 * 1024)
      s.ws.send(`{"type":"state","ack":${s.ack},"world":${json}}`);
  }

  sockets.on('connection', ws => {
    let session;
    let lastPong = performance.now(), budget = 150, last = lastPong;
    const joinTimeout = setTimeout(() => ws.terminate(), 5000);
    const heartbeat = setInterval(() => {
      if (performance.now() - lastPong > 20000) ws.terminate();
      else if (ws.readyState === WebSocket.OPEN) ws.ping();
    }, 8000);
    ws.on('pong', () => { lastPong = performance.now(); });
    ws.on('error', () => ws.terminate());
    ws.on('close', () => {
      clearTimeout(joinTimeout);
      clearInterval(heartbeat);
      if (!session) return;
      session.ws = null;
      session.until = Date.now() + graceMs;
      dirty = true;
    });
    function reject(message) {
      ws.send(JSON.stringify({ type: 'error', message }));
      ws.close(1008, message);
    }
    ws.on('message', (bytes, binary) => {
      if (ws.readyState !== WebSocket.OPEN) return;
      const now = performance.now();
      budget = Math.min(150, budget + (now - last) * 0.12) - 1;
      last = now;
      if (binary || budget < 0) return reject('Invalid input stream');
      let m;
      try { m = JSON.parse(bytes.toString()); } catch { return reject('Invalid JSON'); }
      if (!session) {
        if (m?.type !== 'join' || typeof m.name !== 'string' ||
            (m.token != null && typeof m.token !== 'string')) return reject('Expected join');
        expire();
        const prior = m.token && sessions.get(digest(m.token));
        if (prior?.ws) return reject('Pilot already connected');
        if (!prior && sessions.size >= MAX_PILOTS) return reject('Sector full');
        const token = prior ? m.token : randomBytes(32).toString('base64url');
        const id = prior ? prior.id : randomBytes(8).toString('hex');
        if (!prior) {
          const name = m.name.replace(/[^a-z0-9 _-]/gi, '').trim().slice(0, 16);
          addPlayer(world, id, name || 'Pilot');
        }
        clearTimeout(joinTimeout);
        session = { ws, id, ack: 0, seq: 0, pending: [], input: null, lastInput: now };
        sessions.set(digest(token), session);
        dirty = true;
        ws.send(JSON.stringify({ type: 'welcome', id, token, resumed: !!prior }));
        return snapshot(session, JSON.stringify(world));
      }
      if (!validInput(m, session.seq)) return reject('Invalid controls');
      const scale = Math.max(1, Math.hypot(m.x, m.y));
      const cmd = { x: m.x / scale, y: m.y / scale, action: m.action, brake: m.brake, seq: m.seq, fit:m.fit };
      // Preserve quick down/up taps across a tick, coalesce redundant movement.
      const queue = session.pending;
      if (!queue.at(-1)?.fit && queue.at(-1)?.action === cmd.action) queue.pop();
      if (queue.length >= 8) return reject('Too many action changes');
      queue.push(cmd);
      session.lastInput = now;
      session.seq = cmd.seq;
    });
  });

  function tick(now) {
    const inputs = {};
    for (const s of sessions.values()) {
      if (!s.ws || now - s.lastInput > 500) {
        const pilot = world.players.find(p => p.id === s.id);
        if (pilot) delete pilot.controls;
        s.pending = [];
        s.input = null;
        continue;
      }
      if (s.pending.length) s.input = s.pending.shift();
      if (!s.input) continue;
      inputs[s.id] = s.input;
      // The latest analogue state is safe to predict. Never repeat a purchase.
      const { x, y, action, brake } = s.input;
      const pilot = world.players.find(p => p.id === s.id);
      pilot.controls = { x, y, action, brake };
      if (s.input.fit) s.input = { ...s.input, fit:undefined };
      s.ack = s.input.seq;
    }
    step(world, inputs);
    dirty = true;
    if (world.tick % 4 === 0) {
      const json = JSON.stringify(world);
      for (const s of sessions.values()) snapshot(s, json);
    }
  }
  let lastFrame = performance.now(), elapsed = 0;
  const clock = setInterval(() => {
    const now = performance.now();
    elapsed = Math.min(100, elapsed + now - lastFrame);
    lastFrame = now;
    expire();
    if (![...sessions.values()].some(s => s.ws)) { elapsed = 0; return; }
    while (elapsed >= FRAME_MS) {
      tick(now);
      elapsed -= FRAME_MS;
    }
  }, 8);
  const save = setInterval(checkpoint, 10000);
  server.shutdown = async () => {
    clearInterval(clock);
    clearInterval(save);
    for (const ws of sockets.clients) ws.terminate();
    sockets.close();
    await new Promise(resolve => server.close(resolve));
    checkpoint();
    await writing;
  };
  return server;
}

if (process.argv[1] && import.meta.url === pathToFileURL(process.argv[1]).href) {
  const saveFile = process.env.FRONTIER_SAVE ?? 'saves/frontier.json';
  const server = createServer({ saveFile: saveFile === 'off' ? null : saveFile });
  server.listen(Number(process.env.PORT || 8787), process.env.HOST || '127.0.0.1', () => {
    console.log('Signal frontier listening on port', server.address().port);
  });
  for (const signal of ['SIGINT', 'SIGTERM']) process.once(signal, () => server.shutdown());
}
