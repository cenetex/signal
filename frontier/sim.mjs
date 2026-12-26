import { lockHint, mineralName, nextDeposit } from './geology.mjs'
import { remember } from './memory.mjs'

// The only clock is step(). A JSON snapshot contains everything required to
// continue a sector, including the ore generator and button-edge state.
export const DT = 1 / 60
export const REACH = 175
export const INTAKE = 92
export const SURVEY = 180
export const FREIGHT_FEE = 24
export const MAIL_FEE = 60
export const MAIL_LEGS = 4
export const LANE_RADIUS = 140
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
  if(w.geology && kind==='rock') rock.mineral=nextDeposit(w)
  w.rocks.push(rock)
  return rock
}

function event(w, type, at, text, actor, angle = 0, power = 1, details = {}) {
  w.events.push({ id: ++w.serial, tick: w.tick, type, x: at.x, y: at.y,
    text, playerId: actor.id, angle, power, ...details })
  remember(w, w.events.at(-1), actor)
  if (w.events.length > 24) w.events.shift()
}

function relay(name, x, y, online = false) {
  return { id: name.split(' ')[0], name, x, y, r: online ? 60 : 46, online, range: 920 }
}

// Keep the original relay list stable. A beacon can transmit and its dock
// can repair hulls before the site is a commissioned station.
export function ensureFrontier(w,industrial=false) {
  // Convert a saved relay tow into one prepaid construction order. Ore
  // stock in old solo campaigns was already credited to their yard.
  if(!w.line && w.stations.length===4 && (w.need || industrial)){
    const legacy=w.rocks.filter(r=>r.kind==='coil')
    w.line={origin:{x:-108,y:106},target:Math.min(3,w.stage+1),phase:'waiting',progress:0,loads:0,ticks:0,industrial}
    if(legacy.length){
      const pilot=w.players.find(p=>legacy.some(r=>r.id===p.tow)) || w.players[0]
      for(const ship of [...w.players,...w.npcs]) if(legacy.some(r=>r.id===ship.tow)) ship.tow=null
      w.rocks=w.rocks.filter(r=>r.kind!=='coil')
      if(w.need && pilot) queueMine(w,pilot)
    }
  }
  if(w.line){
    // The freighter's berth now sits one crane reach below the crusher.
    if(w.line.origin.x===192) w.line.origin={x:-108,y:106}
    if(industrial) w.line.industrial=true
  }
  w.history ??= []
  w.chronicleVersion ??= 0
  w.sites ??= [
    { ...relay('Haven', 1190, -1020), id: 'haven', owner: 'npc1', parent: 1 },
    { ...relay('Farwatch', 2720, 660), id: 'farwatch', owner: 'npc2', parent: 3 }
  ].map(site => ({ ...site, discovered: false, built: 0, stock: 0 }))
  // Seed the flanks once, including on old saves. Never materialize
  // a boulder across an existing hull, structure or tow.
  if (!w.belt) {
    w.belt=true
    const occupied = [...w.stations,...w.sites,...w.players,...w.npcs]
    for (const [x,y,r] of [[-172,-258,57],[380,-155,48],[296,157,52],
      [970,-936,49],[1412,-1085,62],[1570,-889,38],[1450,-365,55],
      [2015,-424,49],[2310,560,51],[2770,444,62],[2475,796,51]]) {
      const pos={x,y}
      if (occupied.some(o=>distance(pos,o)<r+o.r+32) ||
          w.rocks.some(o=>distance(pos,o)<r+o.r+10)) continue
      spawn(w,'rock',x,y,r).angle=r*0.37
    }
  }
  if (!w.post) {
    // Old saves can already have both markets.
    w.post = []
    sendMail(w)
  }
  for (const n of w.npcs) n.job ??= n.distress ? 'Await rescue' : 'Survey belt'
  return w
}

export function orePrice(site, player) {
  const trust = player?.bonds?.[site.owner]?.trust ?? 0
  return Math.max(12, 36 - 6 * site.stock) + 2 * trust
}

function survey(w, p) {
  for (const site of w.sites) {
    if (site.discovered || !w.stations[site.parent].online || distance(p, site) > SURVEY) continue
    site.discovered = true
    p.credits += 20
    event(w, 'discovery', site, site.name + ' surveyed  +20', p, 0, 1, { siteId: site.id })
    // A wreck exposes a local seam. The material still needs to be mined
    // and carried back to the parent ring's press.
    const parent = w.stations[site.parent]
    const side = bearing(parent, site) + Math.PI / 2
    for (const t of [0.4, 0.64]) {
      const x = parent.x + t * (site.x - parent.x) + Math.cos(side) * 130
      const y = parent.y + t * (site.y - parent.y) + Math.sin(side) * 130
      if (![...w.players, ...w.npcs, ...w.rocks].some(a => distance(a, { x, y }) < a.r + 95))
        spawn(w, 'rock', x, y, 29)
    }
  }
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
  return ensureFrontier(w)
}

// A separate solo starting point for pilots who want a short mail run.
export function postalWorld() {
  const w = createWorld()
  w.stage = 3
  w.need = 0
  delete w.line
  for (const s of w.stations) s.online = true
  for (const s of w.sites) {
    Object.assign(s, { online: true, discovered: true, built: 3 })
    const n = w.npcs.find(n => n.id === s.owner)
    Object.assign(n, { x: s.x - 240, y: s.y, distress: false, job: 'Survey ' + s.name })
  }
  const p = addPlayer(w, 'local', 'Kestrel')
  p.x = w.sites[0].x - 53
  p.y = w.sites[0].y - 47
  p.angle = bearing(...w.sites)
  sendMail(w)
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

export function target(w, p, mineral='', range=reach(p)) {
  if (p.respawn || p.tow) return null
  let best = null
  for (const rock of w.rocks) {
    if (mineral && rock.mineral!==mineral) continue
    const d = distance(rock, p)
    if (d > range || rock.flight || claimed(w, rock)) continue
    range = d
    best = rock
  }
  return best
}

function split(w, rock, actor) {
  w.rocks.splice(w.rocks.indexOf(rock), 1)
  const angle = bearing(rock, actor)
  event(w, 'break', rock, mineralName(rock)+' exposed', actor, angle, 1, { radius:rock.r })
  for (const dir of [angle, angle + Math.PI]) {
    const ore = spawn(w, 'ore', rock.x + 18 * Math.cos(dir), rock.y + 18 * Math.sin(dir), 11)
    // The rear fragment of a geode is its silicate shell.
    if(rock.mineral) ore.mineral=rock.mineral==='jewel' && dir!==angle?'silica':rock.mineral
    if (rock.origin) ore.origin = rock.origin
    ore.vx = rock.vx + 32 * Math.cos(dir)
    ore.vy = rock.vy + 32 * Math.sin(dir)
  }
}

function latch(w, p, item) {
  p.tow = item.id
  p.beam = null
  const label = item.kind === 'mail' ? 'Letter' : item.kind === 'frame' ? 'Frame' : mineralName(item)
  event(w, 'tow', item, label + ' locked', p)
}

function release(w, p, item) {
  const ore = item.kind === 'ore'
  const speed = ore ? 530 : 48
  item.vx = Math.cos(p.angle) * speed + 0.35 * p.vx
  item.vy = Math.sin(p.angle) * speed + 0.35 * p.vy
  item.owner = p.id
  item.flight = ore ? 75 : 12
  p.tow = null
  event(w, 'throw', item, ore ? mineralName(item)+' away' : item.kind === 'mail' ? 'Letter released' : 'Frame released', p, p.angle)
}

function tool(w, p, down, mineral) {
  const tap = down && !p.pressed
  p.pressed = down
  if (!down) p.beam = null
  if (p.tow) {
    if (tap) release(w, p, cargo(w, p.tow))
    return
  }
  // Continuing to hold after launch or handoff must not fire a second tool.
  if (!tap && !p.beam) return
  const item = p.beam ? cargo(w, p.beam) : target(w, p, mineral)
  if (!item || distance(item, p) > reach(p)) {
    p.beam = null
    return
  }
  // Crew, mail flights and older saves have integrated tools.
  if (item.kind !== 'rock') {
    if (p.handling?.tractor !== false) latch(w, p, item)
    return
  }
  if (p.handling?.laser === false) { p.beam = null; return }
  const locked = lockHint(w,item,p)
  if (locked) {
    p.beam = null
    if (tap) event(w,'locked',item,locked,p)
    return
  }
  p.beam = item.id
  item.cut ??= bearing(item, p)
  item.cutPose ??= item.angle
  item.hp -= (0.45 + p.signal * 0.55) * (p.handling?.cutter ? 2 : 1)
  if (item.hp <= 0) {
    split(w, item, p)
    p.beam = null
    if (p.handling?.tractor !== false) latch(w, p, w.rocks.at(-2))
  }
}

function refit(w, p, request) {
  const choice = request === 'winch' || request === 'shield' ? request : null
  if (choice === p.fitPressed) return
  p.fitPressed = choice
  if (!choice || p.fit === choice || !w.stage || p.credits < FIT_COST) return
  if (![...w.stations, ...w.sites].some(s => s.online && distance(p, s) <= INTAKE)) return
  p.credits -= FIT_COST
  p.fit = choice
  event(w, 'fit', p, (choice === 'winch' ? 'Winch' : 'Shield') + ' fitted  −' + FIT_COST, p)
}

// Only a loaded tug travelling along the lit corridor gets the boost.
export function express(w, p) {
  if (!p.tow || w.post?.length !== MAIL_LEGS) return false
  const [a, b] = w.sites
  const dx = b.x - a.x, dy = b.y - a.y, x = p.x - a.x, y = p.y - a.y
  const length = Math.hypot(dx, dy), along = (x * dx + y * dy) / length
  return along >= 0 && along <= length && Math.abs(x * dy - y * dx) <= LANE_RADIUS * length &&
    Math.abs(p.vx * dx + p.vy * dy) > 0.85 * length * Math.hypot(p.vx, p.vy)
}

// Match the original Tug in server/game_sim.c and server/sim_ship.c.
// Y grows down on the canvas, so positive rotation is clockwise.
export const TURN_RATE = 2.75
export const BRAKE = 180
// A short burst from the main engines arrests a backing manoeuvre.
const REVERSE_STOP = 300 * 1.6
function helm(p, input, speed) {
  p.turn = input.park ? 0 : limit((input.turn || 0) + 1, 2) - 1
  p.angle += p.turn * TURN_RATE * DT * ((p.handling?.turn ?? 100) / 100)
  if (p.angle > Math.PI) p.angle -= TAU
  if (p.angle < -Math.PI) p.angle += TAU

  const throttle = input.park ? 0 : limit(input.thrust || 0, 1)
  const back = !!input.brake && !input.park
  // Only a fresh press from rest may start reverse. Keep the latch in
  // the snapshot so prediction and replay agree even across a full stop.
  // Turning the hull around during a coast must preserve momentum.
  p.stopping = !throttle && speed > 0 && !!(p.stopping || (p.reverse && !back))
  p.reverse = back && !throttle && (p.backHeld ? !!p.reverse : speed === 0)
  p.backHeld = back
  p.braking = p.stopping || !!input.park || (back && !throttle && !p.reverse)
  p.thrust = throttle > 0
  p.boost = p.thrust && !!input.boost
  p.boostTime = p.boost ? Math.min(5, (p.boostTime || 0) + DT) : 0
  if (p.braking) {
    const impulse = (p.stopping ? REVERSE_STOP : BRAKE) * DT
    if (speed <= impulse) {
      p.vx = p.vy = 0
      p.stopping = false
      p.braking = !!input.park || back
    } else {
      const factor = 1 - impulse / speed
      p.vx *= factor
      p.vy *= factor
    }
  } else if (throttle || p.reverse) {
    const boost = p.boost ? 1.6 + 0.4 * Math.exp(-3 * p.boostTime) : 1
    const accel = p.reverse ? -BRAKE : throttle * 3 * (p.handling?.thrust ?? 100) * boost * (0.55 + 0.45 * p.signal)
    p.vx += Math.cos(p.angle) * accel * DT
    p.vy += Math.sin(p.angle) * accel * DT
  } else if (speed < 0.5) {
    // Match the instrument's zero reading at the tail of passive drag.
    p.vx = p.vy = 0
  }
}

function fly(w, p, input) {
  let home = w.stations[0], d = distance(p, home)
  for (const s of w.stations) {
    if (s.online && distance(p, s) < d) {
      home = s
      d = distance(p, s)
    }
  }
  for (const site of w.sites) {
    if (site.built && distance(p, site) < d) {
      home = site
      d = distance(p, site)
    }
  }
  p.signal = limit((home.range - d) / 410, 1)
  if (d <= INTAKE && (home.online || home.built >= 2)) p.hull = Math.min(100, p.hull + 18 * DT)
  const npc = p.distress === false
  const speed = Math.hypot(p.vx, p.vy)
  if (npc) {
    // The salvage autopilot commands a world-space vector. Pilots never do.
    const { x, y } = input
    p.thrust = Math.hypot(x, y) > 0.04
    if (p.thrust) {
      p.angle = Math.atan2(y, x)
      const impulse = DT * 415 * (0.55 + p.signal * 0.45)
      p.vx += x * impulse
      p.vy += y * impulse
    }
  } else {
    helm(p, input, speed)
  }
  // A soft horizon keeps a disabled pilot and their cargo recoverable.
  if (d > home.range) {
    const pull = limit(1.6 * (d - home.range), 620) * DT / d
    p.vx += (home.x - p.x) * pull
    p.vy += (home.y - p.y) * pull
  }
  // Come off boost by coasting rather than clipping momentum in a tick.
  const cruise = express(w, p) ? 300 : p.tow && !p.handling?.rack ? 214 : 255
  const max = npc ? cruise : Math.max(speed, cruise * (p.boost ? 1.35 : 1))
  const damping = npc ? (p.thrust ? 0.98 : 0.965) : 1 / (1 + (p.tow ? 0.6 : 0.45) * DT)
  const drag = Math.min(damping, max / Math.max(1, Math.hypot(p.vx, p.vy)))
  p.vx *= drag
  p.vy *= drag
  p.x += p.vx * DT
  p.y += p.vy * DT
}

function needsFrame(w, site) {
  return site.built + w.rocks.filter(r => r.siteId === site.id).length < 3
}

function pilotNearby(w, r) {
  return w.players.some(p => !p.respawn && !p.tow && distance(p, r) <= reach(p))
}

function salvage(w, p, center, radius, priority) {
  let nearest
  for (const r of w.rocks) {
    if (r.kind !== 'ore' || r.flight || claimed(w, r) || distance(center, r) > radius) continue
    if (priority && pilotNearby(w, r)) continue
    if (!nearest || distance(p, r) < distance(p, nearest)) nearest = r
  }
  return nearest
}

// Founders use the same physical handoffs as pilots. Give pilots the first
// six seconds on every new frame and first refusal within grapple range.
function autopilot(w, p) {
  const depot = w.stations[0]
  const site = w.sites.find(s => s.owner === p.id && s.discovered)
  const parent = site && w.stations[site.parent]
  let goal, destination
  if (p.tow) {
    goal = site && p.route === site.id ? site : parent && p.route === parent.id ? parent : depot
    // A pilot may have filled the last press slot en route. Carry the
    // surplus onward to supply the market as soon as it opens.
    if (parent && goal === parent && !needsFrame(w, site)) {
      if (site.online) p.route = site.id
      goal = site
    }
    p.job = 'Deliver to ' + goal.name
  } else {
    if (site?.contributed) {
      goal = w.rocks.find(r => r.siteId === site.id && !r.flight && r.available <= w.tick &&
        !claimed(w, r) && !pilotNearby(w, r))
      if (goal) {
        p.job = 'Collect frame'
        destination = site
      }
    }
    // Keep GULL-7's original supply line running until the main chain is lit.
    if (!goal && p.id === 'npc1' && !w.line?.industrial && w.need && w.stock < w.need) {
      goal = salvage(w, p, depot, 880, !!site)
      destination = depot
    }
    if (site && !goal && (site.online ? site.stock < 3 : needsFrame(w, site))) {
      goal = salvage(w, p, parent, parent.range + 90, true)
      destination = site.online ? site : parent
    }
    if (goal?.kind === 'ore') p.job = 'Salvage '+(goal.mineral||'ferrite')
    if (goal && distance(p, goal) < 90) {
      latch(w, p, goal)
      p.route = destination.id
      goal = destination
      p.job = 'Deliver to ' + goal.name
    }
  }
  if (!goal) {
    const phase = w.tick * DT * 0.32 + (p.id === 'npc1' ? 0 : Math.PI)
    const anchor = site?.online ? site : parent ?? (p.id === 'npc1' ? w.stations[1] : depot)
    p.job = site ? 'Survey ' + site.name : 'Survey belt'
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
  // Leave space for a miner lining up a cut, especially at launch.
  if (!destination && !p.tow) for (const pilot of w.players) {
    if (pilot.respawn || Math.hypot(pilot.vx,pilot.vy)>20) continue
    const dx=p.x-pilot.x, dy=p.y-pilot.y, d=Math.hypot(dx,dy)
    if (d>125 || !d || x*dx + y*dy>0) continue
    const repel = Math.min(1.6,(125-d)/38)
    x+=dx/d*repel
    y+=dy/d*repel
    const norm=Math.max(1,Math.hypot(x,y))
    x/=norm
    y/=norm
  }
  const throttle = goal === site ? 0.57 : 0.36
  fly(w, p, { x: x * throttle, y: y * throttle })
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
  } else if (r.kind === 'frame' || r.kind === 'mail') {
    // A wrecked tug never strands the only part on the far side of the sector.
    const home = r.kind === 'mail' ? w.sites.find(s => s.id === r.fromId)
      : w.stations[w.sites.find(s => s.id === r.siteId)?.parent ?? 0]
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

// One physical letter at a time. A lost tow drifts back to the sender.
function sendMail(w) {
  if (w.post.length >= MAIL_LEGS || !w.sites.every(s => s.online) ||
      w.rocks.some(r => r.kind === 'mail')) return
  const from = w.sites[w.post.length % 2], to = w.sites[1 - w.post.length % 2]
  const angle = bearing(from, to)
  const letter = spawn(w, 'mail', from.x + 74 * Math.cos(angle), from.y + 74 * Math.sin(angle), 15)
  letter.fromId = from.id
  letter.toId = to.id
}

function frontierHandoff(w, p, item) {
  if (item.kind === 'mail') {
    const dest = w.sites.find(s => s.id === item.toId)
    if (distance(item, dest) > INTAKE) return false
    w.post.push({ by: p.name, tick: w.tick })
    p.credits += MAIL_FEE
    const msg = w.post.length === MAIL_LEGS ? 'Express lane open' : 'Letter delivered'
    event(w, 'mail', dest, msg + '  +' + MAIL_FEE, p, 0, 1, { siteId: dest.id })
    return true
  }
  for (const site of w.sites) {
    if (!site.discovered) continue
    const parent = w.stations[site.parent]
    const details = { siteId: site.id }
    if (item.kind === 'frame' && item.siteId === site.id && distance(item, site) <= INTAKE) {
      if (w.players.includes(p)) site.contributed = true
      site.built++
      site.online = site.built === 3
      p.credits += 30
      const service = ['Beacon online', 'Dock online', 'Market online'][site.built - 1]
      event(w, 'build', site, site.name + '  /  ' + service + '  +30', p, 0, 1, details)
      if (site.online) event(w, 'founded', site, site.name + ' commissioned', p, 0, 1, details)
      return true
    }
    if (item.kind !== 'ore') continue
    if (site.online && distance(item, site) <= INTAKE) {
      const extra = item.origin && item.origin !== site.id ? FREIGHT_FEE : 0
      const payout = orePrice(site, p) + extra
      if (!site.stock) site.consumeAt = w.tick + 1800
      site.stock++
      p.credits += payout
      event(w, 'trade', site, site.name + (extra ? '  /  Express freight  +' : '  /  '+mineralName(item)+'  +') + payout, p, 0, 1, { ...details, mineral:item.mineral||'ferrite' })
      return true
    }
    if (!site.online && distance(item, parent) <= INTAKE && needsFrame(w, site)) {
      // The three physical slots include in-transit and dropped frames.
      const angle = bearing(parent, site)
      const frame = spawn(w, 'frame', parent.x + 76 * Math.cos(angle),
        parent.y + 76 * Math.sin(angle), 16)
      if (w.players.includes(p)) site.contributed = true
      frame.siteId = site.id
      frame.available = w.tick + 360
      p.credits += 12
      event(w, 'fabrication', parent, site.name + ' frame ready  +12', p, 0, 1, details)
      return true
    }
  }
  return false
}

function handoff(w, p) {
  const item = cargo(w, p.tow)
  if (!item) return
  if (frontierHandoff(w, p, item)) {
    w.rocks.splice(w.rocks.indexOf(item), 1)
    p.tow = null
    if (item.kind === 'ore') w.delivered++
    if (item.kind === 'mail' || item.kind === 'frame') sendMail(w)
    return
  }
  if (item.kind === 'frame' || item.kind === 'mail') return
  const home = w.stations[0]
  if (distance(item, home) > INTAKE) return
  w.rocks.splice(w.rocks.indexOf(item), 1)
  p.tow = null
  p.credits += 12
  w.delivered++
  const {id,x,y,r,angle}=item
  event(w, 'sell', home, p.name + ' delivered '+(item.mineral||'ferrite')+'  +12', p, 0, 1,
    { mineral:item.mineral||'ferrite', source:{id,x:x-home.x,y:y-home.y,r,angle} })
  // The shared sector runs on pooled ore. Campaigns use physical stock
  // in Prospect's yard, so a sale can never also fund a free installation.
  if(w.need && !w.line?.industrial){
    w.stock = Math.min(w.stock + 1, w.need)
    if(w.players.includes(p)) w.line.sponsor=p.id
    if(w.stock===w.need) queueMine(w,w.players.find(a=>a.id===w.line.sponsor) || p)
  }
}

const exportsBySite=['','copper','silica','ferrite']
function startLeg(line,phase,duration){
  Object.assign(line,{phase,duration,ticks:0,progress:0})
}

export function queueMine(w,p){
  const l=w.line
  if(!l || !w.need || l.order || !w.stations[w.stage+1]) return false
  // One constructor. A paid order may queue behind a regular pickup.
  l.order={target:w.stage+1,id:p.id,name:p.name}
  if(l.phase==='waiting') buildMine(l)
  return true
}

function buildMine(l){
  l.target=l.order.target
  l.freight=exportsBySite[l.target]
  startLeg(l,'assembly',l.industrial?120:36)
}

// The industrial clock also ticks at the refinery helm. The network
// server advances its simpler shared orders from step() instead.
export function advanceFreight(w,yard,unload,infeed){
  const l=w.line
  if(!l) return
  if(l.phase==='waiting'){
    if(l.order) return buildMine(l)
    if(!yard || !w.stage || ++l.ticks<300) return
    // Round robin. A full receiver does not starve the other mines.
    for(let i=0;i<w.stage;i++){
      const n=1+((l.last||0)+i)%w.stage
      const key=exportsBySite[n]
      if(yard[key]+(infeed?.filter(lot=>lot.input===key).length||0)>=24) continue
      l.target=n
      l.freight=key
      startLeg(l,'outbound',120+n*60)
      break
    }
    return
  }
  l.ticks=Math.min(l.duration,l.ticks+1)
  l.progress=l.ticks/l.duration
  if(l.ticks<l.duration) return
  const travel=l.industrial?120+l.target*60:60+l.target*32
  if(l.phase==='assembly') return startLeg(l,'outbound',travel)
  if(l.phase==='outbound'){
    if(l.target<=w.stage) return startLeg(l,'return',travel)
    return startLeg(l,'install',l.industrial?90:36)
  }
  if(l.phase==='return'){
    if(!unload) return
    unload(l.freight)
    delete l.first
    l.loads++
    l.last=l.target
    startLeg(l,'waiting',0)
    return l.freight
  }
  if(l.phase!=='install' || l.target!==w.stage+1 || l.order?.target!==l.target) return
  const station=w.stations[l.target]
  const p=w.players.find(p=>p.id===l.order.id) || {...l.order,credits:0}
  delete l.order
  delete l.sponsor
  startLeg(l,l.industrial?'return':'waiting',l.industrial?travel:0)
  if(l.industrial) l.first=true
  station.online = true
  w.stage++
  w.stock = 0
  w.need = w.stage < w.stations.length - 1 ? w.stage + 1 : 0
  p.credits += 50
  event(w, 'link', station, station.name + ' online  +50', p)
  const gull = w.npcs[0]
  if (gull?.distress) {
    gull.distress = false
    gull.job = 'Return to Prospect'
    event(w, 'rescue', gull, 'GULL-7  /  Signal restored. Heading home.', p)
  }
}

const solid = (r, p) => (r.kind === 'rock' && r.mineral!=='gas') || (r.kind === 'ore' && r.flight && r.owner !== p.id)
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
  const source = a.flight ? { throwerId: a.owner } : {}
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
  event(w, loss ? 'hit' : 'bump', p, loss ? 'Hull −' + loss : '', p, angle, Math.min(speed / 250, 1), source)
  if (loss) p.grace = 25
  if (!p.hull) {
    p.respawn = 2
    p.beam = p.tow = null
    p.thrust = p.boost = p.reverse = p.braking = p.stopping = false
    p.boostTime = p.turn = 0
    p.vx = p.vy = 0
    event(w, 'death', p, a.kind === 'rock' ? 'Asteroid impact' : 'Thrown '+(a.mineral||'ferrite'), p, angle, 1, source)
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

// Two small seams feed the new route. Leave the channel itself clear.
function replenishFreight(w, ships) {
  if (w.post.length !== MAIL_LEGS) return
  for (const s of w.sites) {
    if (w.rocks.length >= 40 || w.rocks.some(r => r.kind === 'rock' && r.origin === s.id)) continue
    const angle = bearing(s, w.sites.find(other => other !== s)) + 0.82
    const pos = { x: s.x + 300 * Math.cos(angle), y: s.y + 300 * Math.sin(angle) }
    if (!ships.some(p => distance(pos, p) < 205) && !w.rocks.some(a => distance(pos, a) < 100))
      spawn(w, 'rock', pos.x, pos.y, 29).origin = s.id
  }
}

// Replenish vacant pockets without spawning over a pilot. Culling only
// inaccessible loose ore bounds snapshots even after long multiplayer runs.
function replenish(w, ships) {
  w.rocks = w.rocks.filter(a => a.kind !== 'ore' || a.flight || claimed(w, a)
    || w.stations.some(s => s.online && distance(a, s) < s.range + 300)
    || w.sites.some(s => s.built && distance(a, s) < s.range + 300))
  if (w.rocks.length >= 38 || w.rocks.filter(a => a.kind === 'rock').length >= 28) return
  const angle = random(w) * TAU, radius = 245 + 460 * random(w)
  const pos = { x: radius * Math.cos(angle), y: radius * Math.sin(angle) }
  if (!ships.some(p => distance(pos, p) < 205) && !w.rocks.some(a => distance(pos, a) < 100)) {
    spawn(w, 'rock', pos.x, pos.y, 22 + Math.floor(20 * random(w)))
  }
}

export function step(w, inputs = {}) {
  if (!w.sites || !w.post) ensureFrontier(w)
  w.tick++
  if(w.line && !w.line.industrial) advanceFreight(w)
  for (const site of w.sites) {
    if (!site.online || !site.stock || w.tick < site.consumeAt) continue
    site.stock--
    site.consumeAt = w.tick + 1800
  }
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
      survey(w, p)
      tool(w, p, Boolean(input.action), p.handling && input.mineral)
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
  if (w.tick % 180 === 0) {
    replenishFreight(w, ships)
    replenish(w, ships)
  }
}
