// The only clock is step(). A JSON snapshot contains everything required to
// continue a sector, including the ore generator and button-edge state.
export const DT = 1 / 60
export const REACH = 175
export const INTAKE = 92
export const FIT_COST = 40
export const reach = p => p.fit === 'winch' ? 265 : REACH
const TAU = Math.PI * 2
const distance = (a, b) => Math.hypot(b.x - a.x, b.y - a.y)
const bearing = (a, b) => Math.atan2(b.y - a.y, b.x - a.x)
const cargo = (w, id) => w.rocks.find(r => r.id === id)
const limit = (x, hi) => Math.max(0, Math.min(x, hi))

function random(w) {
  w.seed = (Math.imul(w.seed, 1664525) + 1013904223) >>> 0
  return w.seed / 4294967296
}

function body(id, x, y, r) {
  return { id, x, y, r, vx: 0, vy: 0, angle: 0 }
}

function spawn(w, kind, x, y, r) {
  const maxHp = kind === 'rock' ? Math.round(r * 2.4) : 1
  const rock = { ...body('r' + ++w.serial, x, y, r), kind, hp: maxHp, maxHp }
  w.rocks.push(rock)
  return rock
}

function event(w, type, at, text, actor, angle = 0, power = 1) {
  w.events.push({ id: ++w.serial, tick: w.tick, type, x: at.x, y: at.y,
    text, playerId: actor.id, angle, power })
  if (w.events.length > 24) w.events.shift()
}

function relay(name, x, y, online = false) {
  return { id: name.split(' ')[0], name, x, y, r: online ? 60 : 46, online, range: 920 }
}

function ship(id, name, x, y) {
  return { ...body(id, x, y, 13), name, hull: 100, credits: 0, tow: null,
    beam: null, signal: 1, respawn: 0, thrust: false, pressed: false, grace: 0,
    fit: null, fitPressed: null }
}

export function createWorld(seed = 7) {
  const w = {
    tick: 0, seed: seed >>> 0, serial: 0, stage: 0, stock: 0, need: 1, delivered: 0,
    players: [], rocks: [], events: [],
    stations: [relay('Prospect Refinery', 0, 0, true), relay('Cinder', 820, -140),
      relay('Narrows', 1480, 260), relay('Terminus', 2190, -120)],
    npcs: [
      { ...ship('npc1', 'GULL-7', 935, -73), distress: true, signal: 0 },
      { ...ship('npc2', 'FINCH', -125, -160), distress: false }
    ]
  }
  spawn(w, 'rock', 302, 0, 32)
  for (const [x, y] of [[-230, 30], [75, 217], [175, -232], [436, 174],
    [524, -220], [-386, -296], [-392, 314], [715, 154], [1145, -36],
    [1037, 345], [1360, -178], [1630, 68], [1780, 370], [2000, -305],
    [1960, 155], [2400, -55]]) {
    const a = spawn(w, 'rock', x, y, 23 + Math.floor(random(w) * 21))
    a.angle = random(w) * TAU
  }
  return w
}

export function addPlayer(w, id, name) {
  const known = w.players.find(p => p.id === id)
  if (known) return known
  let lane = 0
  while (w.players.some(p => Math.hypot(p.x - 192, p.y - lane * 34) < 28))
    lane = lane <= 0 ? 1 - lane : -lane
  const p = ship(id, name, 192, lane * 34)
  w.players.push(p)
  return p
}

export function removePlayer(w, id) {
  w.players = w.players.filter(p => p.id !== id)
}

function claimed(w, rock) {
  return w.players.some(p => p.tow === rock.id) || w.npcs.some(n => n.tow === rock.id)
}

export function target(w, p) {
  if (p.respawn || p.tow) return null
  let best = null, range = reach(p)
  for (const rock of w.rocks) {
    const d = distance(rock, p)
    if (d > range || rock.flight || claimed(w, rock)) continue
    range = d
    best = rock
  }
  return best
}

function split(w, rock, actor) {
  w.rocks.splice(w.rocks.indexOf(rock), 1)
  event(w, 'break', rock, 'Ferrite exposed', actor)
  const angle = bearing(rock, actor)
  for (const dir of [angle, angle + Math.PI]) {
    const ore = spawn(w, 'ore', rock.x + 18 * Math.cos(dir), rock.y + 18 * Math.sin(dir), 11)
    ore.vx = rock.vx + 32 * Math.cos(dir)
    ore.vy = rock.vy + 32 * Math.sin(dir)
  }
}

function latch(w, p, item) {
  p.tow = item.id
  p.beam = null
  event(w, 'tow', item, item.kind === 'coil' ? 'Relay coil locked' : 'Ferrite locked', p)
}

function release(w, p, item) {
  const ore = item.kind === 'ore'
  const speed = ore ? 530 : 48
  item.vx = Math.cos(p.angle) * speed + 0.35 * p.vx
  item.vy = Math.sin(p.angle) * speed + 0.35 * p.vy
  item.owner = p.id
  item.flight = ore ? 75 : 12
  p.tow = null
  event(w, 'throw', item, ore ? 'Ferrite away' : 'Relay coil released', p, p.angle)
}

function tool(w, p, down) {
  const tap = down && !p.pressed
  p.pressed = down
  if (!down) p.beam = null
  if (p.tow) {
    if (tap) release(w, p, cargo(w, p.tow))
    return
  }
  // Continuing to hold after launch or handoff must not fire a second tool.
  if (!tap && !p.beam) return
  const item = p.beam ? cargo(w, p.beam) : target(w, p)
  if (!item || distance(item, p) > reach(p)) {
    p.beam = null
    return
  }
  if (item.kind !== 'rock') return latch(w, p, item)
  p.beam = item.id
  item.hp -= 0.45 + p.signal * 0.55
  if (item.hp <= 0) {
    split(w, item, p)
    latch(w, p, w.rocks.at(-2))
  }
}

function refit(w, p, request) {
  const choice = request === 'winch' || request === 'shield' ? request : null
  if (choice === p.fitPressed) return
  p.fitPressed = choice
  if (!choice || p.fit === choice || !w.stage || p.credits < FIT_COST) return
  if (!w.stations.some(s => s.online && distance(p, s) <= INTAKE)) return
  p.credits -= FIT_COST
  p.fit = choice
  event(w, 'fit', p, (choice === 'winch' ? 'Winch' : 'Shield') + ' fitted  −' + FIT_COST, p)
}

function fly(w, p, input) {
  let home = w.stations[0], d = distance(p, home)
  for (const s of w.stations) {
    if (s.online && distance(p, s) < d) {
      home = s
      d = distance(p, s)
    }
  }
  p.signal = limit((home.range - d) / 410, 1)
  if (d <= INTAKE) p.hull = Math.min(100, p.hull + 18 * DT)
  const x = Number.isFinite(input.x) ? limit(input.x + 1, 2) - 1 : 0
  const y = Number.isFinite(input.y) ? limit(input.y + 1, 2) - 1 : 0
  const magnitude = Math.hypot(x, y)
  p.thrust = magnitude > 0.04 && !input.brake
  if (p.thrust) {
    p.angle = Math.atan2(y, x)
    const thrust = DT * 415 * (0.55 + p.signal * 0.45) / Math.max(1, magnitude)
    p.vx += x * thrust
    p.vy += y * thrust
  }
  // A soft horizon keeps a disabled pilot and their cargo recoverable.
  if (d > home.range) {
    const pull = limit(1.6 * (d - home.range), 620) * DT / d
    p.vx += (home.x - p.x) * pull
    p.vy += (home.y - p.y) * pull
  }
  const max = p.tow ? 214 : 255
  const drag = Math.min(input.brake ? 0.82 : p.thrust ? 0.98 : 0.965,
    max / Math.max(1, Math.hypot(p.vx, p.vy)))
  p.vx *= drag
  p.vy *= drag
  p.x += p.vx * DT
  p.y += p.vy * DT
}

// FINCH surveys the belt. Once rescued GULL-7 recovers loose ore for the
// next link, using the same tow and smelter as a human pilot.
function autopilot(w, p) {
  const depot = w.stations[0]
  let goal
  if (p.tow) goal = depot
  else if (p.id === 'npc1' && w.need && w.stock < w.need) {
    for (const r of w.rocks) {
      if (r.kind !== 'ore' || r.flight || claimed(w, r) || distance(depot, r) > 880) continue
      if (!goal || distance(p, r) < distance(p, goal)) goal = r
    }
    if (goal && distance(p, goal) < 90) {
      latch(w, p, goal)
      goal = depot
    }
  }
  if (!goal) {
    const phase = w.tick * DT * 0.32 + (p.id === 'npc1' ? 0 : Math.PI)
    const anchor = p.id === 'npc1' ? w.stations[1] : depot
    goal = { x: anchor.x + 440 * Math.cos(phase), y: anchor.y + 340 * Math.sin(phase) }
  }
  let x = goal.x - p.x, y = goal.y - p.y
  const scale = 1 / Math.max(100, Math.hypot(x, y))
  x *= scale
  y *= scale
  // Bias steering to one side of the nearest obstructing asteroid.
  for (const a of w.rocks) {
    if (a.kind !== 'rock' || distance(p, a) > a.r + 90) continue
    const dx = a.x - p.x, dy = a.y - p.y
    if (dx * x + dy * y > 0 && Math.abs(dx * y - dy * x) < a.r + 24) {
      const sign = dx * y > dy * x ? 1 : -1
      ;[x, y] = [-y * sign, x * sign]
      break
    }
  }
  fly(w, p, { x: x * 0.36, y: y * 0.36 })
}

function drift(w, r) {
  const ship = w.players.find(p => p.tow === r.id) ?? w.npcs.find(n => n.tow === r.id)
  if (ship) {
    const d = Math.max(1, distance(ship, r))
    const force = (d - 38) * 85 * DT / d
    r.vx += (ship.x - r.x) * force - r.vx * 11 * DT
    r.vy += (ship.y - r.y) * force - r.vy * 11 * DT
  } else if (r.flight) {
    if (--r.flight === 0) delete r.owner
  } else if (r.kind === 'coil') {
    // A disconnected or wrecked tug never strands the only relay coil.
    const home = w.stations[0]
    const d = Math.max(1, distance(r, home))
    const pull = limit(d - 88, 150) * DT / d
    r.vx += (home.x - r.x) * pull - r.vx * DT
    r.vy += (home.y - r.y) * pull - r.vy * DT
  } else {
    const drag = r.kind === 'rock' ? 0.97 : 0.945
    r.vx *= drag
    r.vy *= drag
  }
  r.x += r.vx * DT
  r.y += r.vy * DT
  r.angle += DT * (r.kind === 'rock' ? 0.08 : 0.8)
}

function handoff(w, p) {
  const item = cargo(w, p.tow)
  if (!item) return
  const coil = item.kind === 'coil'
  const home = w.stations[0]
  const station = coil ? w.stations[w.stage + 1] : home
  if (!station || distance(item, station) > INTAKE) return
  w.rocks.splice(w.rocks.indexOf(item), 1)
  p.tow = null
  if (!coil) {
    p.credits += 12
    w.delivered++
    w.stock = Math.min(w.stock + 1, w.need)
    event(w, 'sell', home, p.name + ' delivered ferrite  +12', p)
    if (w.need && w.stock === w.need && !w.rocks.some(r => r.kind === 'coil')) {
      spawn(w, 'coil', 88, 0, 16)
    }
    return
  }
  station.online = true
  w.stage++
  w.stock = 0
  w.need = w.stage < w.stations.length - 1 ? w.stage + 1 : 0
  p.credits += 50
  event(w, 'link', station, station.name + ' online  +50', p)
  const gull = w.npcs[0]
  if (gull.distress) {
    gull.distress = false
    event(w, 'rescue', gull, 'GULL-7  /  Signal restored. Heading home.', p)
  }
}

const solid = (r, p) => r.kind === 'rock' || (r.kind === 'ore' && r.flight && r.owner !== p.id)
function damage(p, speed) {
  const base = Math.max(0, Math.round((speed - 153) * 0.23))
  return p.fit === 'shield' ? Math.ceil(base / 2) : base
}

// Same normal-speed rule for forecast and actual hit. Only closing paths
// count. A fast tangent is harmless even if the closing speed is high now.
export function hazard(w, p) {
  if (p.respawn) return null
  let best = null
  for (const a of w.rocks) {
    if (!solid(a, p)) continue
    const dx = a.x - p.x, dy = a.y - p.y, vx = p.vx - a.vx, vy = p.vy - a.vy
    const dot = dx * vx + dy * vy
    if (dot <= 0) continue
    const R = p.r + a.r
    const speed2 = vx * vx + vy * vy
    const det = dot * dot - speed2 * (dx * dx + dy * dy - R * R)
    if (det <= 0) continue
    const root = Math.sqrt(det)
    const seconds = Math.max(0, (dot - root) / speed2)
    if (seconds > 0.9 || seconds < p.grace * DT ||
        (a.flight && seconds > a.flight * DT)) continue
    const loss = damage(p, root / R)
    if (!loss) continue
    const lethal = loss >= p.hull
    if (best && (lethal !== best.lethal ? best.lethal : best.seconds <= seconds)) continue
    best = { angle: Math.atan2(dy - vy * seconds, dx - vx * seconds), seconds, lethal }
  }
  return best
}

function contact(w, p, a) {
  const d = distance(p, a), reach = p.r + a.r
  if (d >= reach) return
  const angle = bearing(p, a)
  const nx = Math.cos(angle), ny = Math.sin(angle)
  p.x -= nx * (reach - d)
  p.y -= ny * (reach - d)
  const speed = (p.vx - a.vx) * nx + (p.vy - a.vy) * ny
  if (speed <= 0) return
  const kick = Math.min(265, speed * 1.28)
  p.vx -= nx * kick
  p.vy -= ny * kick
  if (a.flight) {
    a.flight = 0
    delete a.owner
    a.vx *= -0.16
    a.vy *= -0.16
  } else {
    a.vx += nx * kick * 0.2
    a.vy += ny * kick * 0.2
  }
  if (speed < 25) return
  const loss = p.grace ? 0 : damage(p, speed)
  if (!loss && w.tick < (p.nextBump ?? 0)) return
  p.nextBump = w.tick + 12
  p.hull = Math.max(0, p.hull - loss)
  event(w, loss ? 'hit' : 'bump', p, loss ? 'Hull −' + loss : '', p, angle, Math.min(speed / 250, 1))
  if (loss) p.grace = 25
  if (!p.hull) {
    p.respawn = 2
    p.beam = p.tow = null
    p.thrust = false
    p.vx = p.vy = 0
    event(w, 'death', p, a.kind === 'rock' ? 'Asteroid impact' : 'Thrown ferrite', p, angle)
  }
}

// Hulls exchange momentum without weaponizing ramming.
function bump(w, a, b) {
  const d = distance(a, b)
  if (d >= a.r + b.r) return
  const angle = bearing(a, b)
  const nx = Math.cos(angle), ny = Math.sin(angle)
  const shift = (a.r + b.r - d) / 2
  const speed = (a.vx - b.vx) * nx + (a.vy - b.vy) * ny
  for (const p of [a, b]) {
    const sign = p === a ? -1 : 1
    p.x += sign * nx * shift
    p.y += sign * ny * shift
    if (speed < 0) continue
    p.vx += sign * nx * speed * 0.65
    p.vy += sign * ny * speed * 0.65
    if (speed > 25 && w.tick >= (p.nextBump ?? 0)) {
      p.nextBump = w.tick + 12
      event(w, 'bump', p, '', p, angle + (p === a ? 0 : Math.PI), Math.min(speed / 300, 1))
    }
  }
}

// Replenish vacant pockets without spawning over a pilot. Culling only
// inaccessible loose ore bounds snapshots even after long multiplayer runs.
function replenish(w, ships) {
  w.rocks = w.rocks.filter(a => a.kind !== 'ore' || a.flight || claimed(w, a)
    || w.stations.some(s => s.online && distance(a, s) < s.range + 300))
  if (w.rocks.length >= 27 || w.rocks.filter(a => a.kind === 'rock').length >= 17) return
  const angle = random(w) * TAU, radius = 245 + 460 * random(w)
  const pos = { x: radius * Math.cos(angle), y: radius * Math.sin(angle) }
  if (!ships.some(p => distance(pos, p) < 205) && !w.rocks.some(a => distance(pos, a) < 100)) {
    spawn(w, 'rock', pos.x, pos.y, 22 + Math.floor(20 * random(w)))
  }
}

export function step(w, inputs = {}) {
  w.tick++
  const ships = [...w.players, ...w.npcs]
  for (const p of ships) {
    if (p.distress) continue
    if (p.respawn > 0) {
      p.respawn = Math.max(0, p.respawn - DT)
      if (p.respawn < 1e-6) {
        p.x = p.y = p.angle = p.respawn = 0
        p.hull = 100
        p.grace = 105
      }
      continue
    }
    if (p.grace > 0) p.grace--
    if (p.distress === false) {
      autopilot(w, p)
    } else {
      const input = inputs[p.id] || {}
      refit(w, p, input.fit)
      fly(w, p, input)
      tool(w, p, Boolean(input.action))
    }
  }
  for (const a of w.rocks) drift(w, a)
  for (let i = 0; i < ships.length; i++) {
    const p = ships[i]
    if (p.respawn || p.distress) continue
    for (const a of w.rocks) {
      if (solid(a, p)) contact(w, p, a)
      if (p.respawn) break
    }
    if (p.respawn) continue
    for (let j = i + 1; j < ships.length; j++) {
      const other = ships[j]
      if (!other.respawn && !other.distress) bump(w, p, other)
    }
    if (p.tow) handoff(w, p)
  }
  if (w.tick % 180 === 0) replenish(w, ships)
}
