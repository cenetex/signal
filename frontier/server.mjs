// One authoritative sector. The browser and server share only the simulation.
import { offlinePage } from './offline.mjs';
import { createServer as httpServer } from 'node:http';
import { createHash, randomBytes } from 'node:crypto';
import { readFileSync } from 'node:fs';
import { mkdir, readFile, rename, writeFile } from 'node:fs/promises';
import { dirname } from 'node:path';
import { pathToFileURL } from 'node:url';
import { WebSocket, WebSocketServer } from 'ws';
import { DT, createWorld, ensureFrontier, addPlayer, removePlayer, step } from './sim.mjs';

const MAX_PILOTS = 8;
const MAX_DORMANT = 128;
const FRAME_MS = DT * 1000;
const assets = new Map([
  ['index.html', 'text/html'], ['styles.css', 'text/css'],
  ...['game', 'sim', 'paint', 'audio', 'memory', 'pilotage', 'flight', 'voxel', 'ejecta', 'cel', 'hulls', 'harbours', 'orbit',
    'galaxy', 'society', 'atlas', 'intel', 'chart', 'leviathan', 'armada', 'scales', 'depth', 'capital', 'range', 'descent', 'ports', 'economy', 'convoys', 'storage', 'materials', 'modules', 'assembly', 'station', 'shipbuilder', 'parts', 'classes', 'hex', 'geology', 'yards', 'factory', 'machines', 'lineart', 'supply', 'foundry', 'bay', 'refit', 'sockets', 'passage', 'belts'].map(name => [name + '.mjs', 'text/javascript']),
]);
const digest = token => createHash('sha256').update(token).digest('hex');

// Keep the ledger identity separate from the hull. Uncrewed ships must
// release cargo and capacity, but a pilot's work belongs to their token.
function profile({ id, name, credits, fit, bonds }) {
  return { id, name, credits, fit: fit ?? null, ...(bonds && { bonds }) };
}

function callsign(request, world, archive) {
  const used = new Set([...world.players, ...world.npcs, ...archive.values()].map(p => p.name.toUpperCase()));
  const base = request.replace(/[^a-z0-9 _-]/gi, '').trim().slice(0, 16).trim() || 'Pilot';
  let name = base;
  for (let n = 2; used.has(name.toUpperCase()); n++) {
    const suffix = '-' + n;
    name = base.slice(0, 16 - suffix.length) + suffix;
  }
  return name;
}

function load(saveFile, graceMs) {
  const sessions = new Map(), archive = new Map();
  if (saveFile) {
    let raw;
    try { raw = readFileSync(saveFile, 'utf8'); }
    catch (err) { if (err.code !== 'ENOENT') throw err; }
    if (raw !== undefined) {
      // A corrupt save must never get silently overwritten by a fresh sector.
      const { version, world, pilots, dormant } = JSON.parse(raw);
      if ((version !== 1 && version !== 2) || !Number.isSafeInteger(world?.tick) ||
          (version === 2 && (!Array.isArray(dormant) || dormant.length > MAX_DORMANT)) ||
          !['players', 'stations', 'rocks', 'npcs', 'events'].every(k => Array.isArray(world[k])) ||
          !Array.isArray(pilots) || pilots.length !== world.players.length) {
        throw new Error('Invalid frontier save');
      }
      const ids = new Set();
      function register(key, id) {
        if (!/^[0-9a-f]{64}$/.test(key) || typeof id !== 'string' || !id ||
            sessions.has(key) || archive.has(key) || ids.has(id))
          throw new Error('Duplicate or invalid saved identity');
        ids.add(id);
      }
      for (const { key, id, lastSeen } of pilots) {
        register(key, id);
        const player = world.players.find(p => p.id === id);
        if (!player || !Number.isFinite(lastSeen)) throw new Error('Invalid saved pilot');
        delete player.controls;
        sessions.set(key, { id, until: lastSeen + graceMs });
      }
      if (version === 2) for (const entry of dormant) {
        register(entry.key, entry.id);
        if (typeof entry.name !== 'string' || !Number.isFinite(entry.credits) ||
            ![null, 'winch', 'shield'].includes(entry.fit)) throw new Error('Invalid saved profile');
        archive.set(entry.key, profile(entry));
      }
      return { world: ensureFrontier(world), sessions, archive };
    }
  }
  return { world: createWorld(), sessions, archive };
}

function validInput(m, previous) {
  return m?.type === 'input' && Number.isSafeInteger(m.seq) && m.seq > previous &&
    Number.isFinite(m.turn) && Math.abs(m.turn) <= 1 &&
    Number.isFinite(m.thrust) && m.thrust >= 0 && m.thrust <= 1 &&
    typeof m.boost === 'boolean' && typeof m.park === 'boolean' &&
    typeof m.action === 'boolean' && typeof m.brake === 'boolean' &&
    (m.fit === undefined || m.fit === 'winch' || m.fit === 'shield');
}

export function createServer({ saveFile = null, graceMs = 45000 } = {}) {
  const { world, sessions, archive } = load(saveFile, graceMs);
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
    const dormant = Array.from(archive, ([key, record]) => ({ key, ...record }));
    const data = JSON.stringify({ version: 2, world, pilots, dormant });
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
    const now = Date.now();
    for (const [key, s] of sessions) {
      if (s.ws || s.until > now) continue;
      archive.set(key, profile(world.players.find(p => p.id === s.id)));
      if (archive.size > MAX_DORMANT) archive.delete(archive.keys().next().value);
      removePlayer(world, s.id);
      sessions.delete(key);
      dirty = true;
    }
  }

  // Cache at most two encodings per broadcast. A late joiner and a slow
  // client that skipped a revision both need a full chronicle before deltas.
  function snapshot(recipients) {
    const version = world.chronicleVersion;
    let full, partial;
    for (const s of recipients) {
      if (s.ws?.readyState !== WebSocket.OPEN || s.ws.bufferedAmount >= 128 * 1024) continue;
      const json = version > 0 && s.sentVersion === version
        ? (partial ??= JSON.stringify({ ...world, history: undefined }))
        : (full ??= JSON.stringify(world));
      s.ws.send(`{"type":"state","ack":${s.ack},"world":${json}}`);
      s.sentVersion = version;
    }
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
        const key = m.token && digest(m.token);
        const prior = sessions.get(key);
        const record = archive.get(key);
        if (prior?.ws) return reject('Pilot already connected');
        if (!prior && sessions.size >= MAX_PILOTS) return reject('Sector full');
        const token = prior || record ? m.token : randomBytes(32).toString('base64url');
        const id = prior?.id ?? record?.id ?? randomBytes(8).toString('hex');
        if (!prior) {
          const player = addPlayer(world, id, record?.name ?? callsign(m.name, world, archive));
          if (record) {
            Object.assign(player, record);
            archive.delete(key);
          }
        }
        clearTimeout(joinTimeout);
        session = { ws, id, ack: 0, seq: 0, pending: [], input: null, lastInput: now };
        sessions.set(digest(token), session);
        dirty = true;
        ws.send(JSON.stringify({ type: 'welcome', id, token, resumed: !!(prior || record), reclaimed: !!record }));
        return snapshot([session]);
      }
      if (!validInput(m, session.seq)) return reject('Invalid controls');
      const { turn, thrust, brake, boost, park, action, seq, fit } = m;
      const cmd = { turn, thrust, brake, boost, park, action, seq, fit };
      // Preserve quick down/up taps across a tick, coalesce redundant movement.
      const queue = session.pending;
      const pending = queue.at(-1);
      if (pending && !pending.fit && pending.action === action && pending.brake === brake &&
          pending.park === park && pending.boost === boost && pending.turn === turn && pending.thrust === thrust) queue.pop();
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
      const { turn, thrust, boost, park, action, brake } = s.input;
      const pilot = world.players.find(p => p.id === s.id);
      pilot.controls = { turn, thrust, boost, park, action, brake };
      if (s.input.fit) s.input = { ...s.input, fit:undefined };
      s.ack = s.input.seq;
    }
    step(world, inputs);
    dirty = true;
    if (world.tick % 4 === 0) snapshot(sessions.values());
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
