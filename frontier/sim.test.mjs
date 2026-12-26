import assert from 'node:assert/strict'
import test from 'node:test'
import { approach } from './testflight.mjs'
import { addPlayer, createWorld, hazard, reach, removePlayer, step, target } from './sim.mjs'

function sector() {
  const w = createWorld()
  const p = addPlayer(w, 'rook', 'Rook')
  const run = (frames, input = {}) => {
    for (let i = 0; i < frames; i++) step(w, { rook: input })
  }
  const flyTo = goal => approach(p, goal, run)
  function mine() {
    assert.equal(target(w, p)?.kind, 'rock')
    run(110, { action: true })
    assert.equal(w.rocks.find(a => a.id === p.tow)?.kind, 'ore')
    flyTo(w.stations[0])
    assert.equal(p.tow, null)
  }
  function install(stage, ...waypoints) {
    // A faster unloaded return can leave GULL-7 on final approach.
    for(let i=0;i<400 && w.stage<stage && !w.line.order;i++) run(1)
    assert.ok(w.stage===stage || w.line.order?.target===stage)
    assert.ok(!w.rocks.some(r=>r.kind==='coil'))
    for(let i=0;i<300 && w.stage<stage;i++) run(1)
    assert.equal(w.stage,stage)
    for (const point of waypoints) flyTo(point)
    flyTo(w.stations[stage])
    assert.equal(w.stage, stage)
    assert.ok(w.stations[stage].online)
    assert.equal(p.tow, null)
    assert.equal(w.stock, 0)
    assert.equal(p.signal, 1)
  }
  return { w, p, run, mine, flyTo, install }
}

test('restore all relays then found Farwatch with FINCH using flight controls alone', () => {
  const { w, p, run, mine, flyTo, install } = sector()
  assert.ok(w.npcs[0].distress)
  mine()
  assert.equal(p.credits, 12)
  install(1)
  assert.equal(w.npcs[0].distress, false)
  assert.ok(w.events.some(e => e.type === 'rescue'))
  assert.ok(w.events.find(e=>e.type==='link').tick < 600, 'first link within ten seconds of uninterrupted play')

  flyTo(w.stations[0])
  run(350, { park: true })
  assert.equal(w.npcs[0].credits, 12)
  flyTo({ x: -124, y: 20 })
  mine()
  install(2)

  flyTo(w.stations[0])
  run(500, { park: true })
  flyTo({ x: 38, y: 98 })
  mine()
  run(500, { park: true })
  install(3, w.stations[2], { x: 1480, y: -110 })
  assert.equal(w.delivered, 6)
  assert.equal(w.need, 0)
  assert.equal(p.credits, 3 * (50 + 12))
  assert.ok(w.events.length <= 24)
  const farwatch = w.sites[1]
  flyTo(farwatch)
  assert.equal(farwatch.surveyor, 'Rook')
  assert.equal(w.sites[0].discovered, false)
  assert.equal(p.bonds[farwatch.owner].trust, 1)

  for (const point of [{ x: 2420, y: 450 }, { x: 2295, y: 265 }]) {
    approach(p, point, run, { standOff: 80 })
    assert.equal(target(w, p)?.kind, 'rock')
    run(130, { action: true })
    flyTo(w.stations[3])
    assert.equal(target(w, p)?.siteId, farwatch.id)
    run(1, { action: true })
    flyTo(farwatch)
  }
  run(3200, { park: true })
  assert.ok(farwatch.online)
  assert.deepEqual(farwatch.builders, ['Rook', 'Rook', 'FINCH'])
  assert.ok(w.history.some(e => e.line === 'FINCH towed in the last frame and opened Farwatch.'))
  assert.ok(w.history.some(e => e.line === 'FINCH supplied Farwatch.'))
})

test('network snapshot can resume mid-beam with identical outcomes', () => {
  const { w, run } = sector()
  run(50, { action: true })
  const copy = JSON.parse(JSON.stringify(w))
  for (let i = 0; i < 900; i++) {
    const inputs = { rook: { action: i < 50, brake: i >= 50 && i < 130, turn: i >= 130 && i < 190 ? 1 : 0 } }
    step(w, inputs)
    step(copy, inputs)
  }
  assert.deepEqual(copy, w)
})

test('a single fragment has one custodian even if both pilots mine simultaneously', () => {
  const { w, p } = sector()
  const other = addPlayer(w, 'jet', 'Jet')
  for (let i = 0; i < 100; i++) {
    step(w, { rook: { action: true }, jet: { action: true } })
  }
  assert.equal(w.events.filter(e => e.type === 'break').length, 1)
  assert.equal([p, other].filter(a => a.tow).length, 1)
  const owner = p.tow ? p : other
  const item = owner.tow
  removePlayer(w, owner.id)
  assert.equal(target(w, w.players[0]).id, item)
})

test('disconnecting the last supplier cannot strand a construction order', () => {
  const { w, p, mine, run } = sector()
  mine()
  assert.ok(w.line.order)
  removePlayer(w, p.id)
  run(600)
  assert.ok(w.stations[1].online)
  assert.equal(w.events.filter(e=>e.type==='link').length,1)
  assert.ok(!w.rocks.some(r=>r.kind==='coil'))
  assert.equal(w.stage, 1)
})

test('held action cannot launch, fresh press throws, victim can see the threat then recover', () => {
  const { w, p, run } = sector()
  const victim = addPlayer(w, 'jet', 'Jet')
  victim.x = 520
  victim.y = 0
  victim.hull = 10
  run(95, { action: true })
  assert.ok(p.tow)
  run(1)
  run(1, { action: true })
  assert.equal(p.tow, null)
  assert.equal(hazard(w, p), null)
  const warning = hazard(w, victim)
  assert.ok(warning?.lethal && warning.seconds > 0.2 && Math.cos(warning.angle) < -0.99)
  run(40)
  assert.ok(victim.respawn > 0)
  const death = w.events.find(e => e.type === 'death')
  assert.equal(death.playerId, victim.id)
  assert.ok(death.x > 490)
  run(130)
  assert.equal(victim.hull, 100)
  assert.equal(victim.respawn, 0)
  assert.ok(Math.hypot(victim.x, victim.y) < 92)
})

test('a low-speed contact gives feedback without damage, a tangent gives no alarm', () => {
  const { w, p, run } = sector()
  p.vx = 245
  p.y = 46
  assert.equal(hazard(w, p), null)
  p.y = 0
  assert.equal(hazard(w, p).lethal, false)
  p.x = 256
  p.vx = 80
  run(5)
  assert.equal(p.hull, 100)
  assert.equal(w.events.filter(e => e.type === 'bump').length, 1)
})

test('refitting costs 40 per change after Cinder, at an online ring only', () => {
  const { w, p, run } = sector()
  p.credits = 119
  p.x = 0
  const request = { fit: 'winch' }
  run(1, request)
  assert.equal(p.fit, null)
  w.stage = 1
  w.stations[1].online = true
  run(1)
  p.x = 93
  run(1, request)
  p.x = 0
  run(1, request) // Entering range while held must not buy retroactively.
  assert.equal(p.credits, 119)
  run(1)
  p.x = w.stations[2].x
  p.y = w.stations[2].y
  run(1, request)
  assert.equal(p.fit, null)
  run(1)
  p.x = w.stations[1].x
  p.y = w.stations[1].y
  p.vx = p.vy = 0
  run(10, request)
  run(1)
  run(1, request)
  assert.equal(p.fit, 'winch')
  assert.equal(p.credits, 79)
  p.x = p.y = 0
  run(1, { fit: 'shield' })
  assert.equal(p.fit, 'shield')
  assert.equal(p.credits, 39)
  run(1, request)
  assert.equal(p.fit, 'shield')
  assert.equal(p.credits, 39)
  assert.equal(w.events.filter(e => e.type === 'fit').length, 2)
})

test('the winch extends both beam acquisition and sustained mining', () => {
  const { w, p, run } = sector()
  p.x = 116
  assert.equal(reach(p), 175)
  assert.equal(target(w, p), null)
  p.fit = 'winch'
  assert.equal(reach(p), 265)
  assert.equal(target(w, p), w.rocks[0])
  run(80, { action: true })
  assert.equal(w.rocks.find(a => a.id === p.tow)?.kind, 'ore')
})

test('shield halves damage rounded up and turns a fatal forecast into a survivable hit', () => {
  const { w, p, run } = sector()
  p.x = 256
  p.vx = 245
  p.hull = 15
  assert.ok(hazard(w, p).lethal)
  p.fit = 'shield'
  assert.equal(hazard(w, p).lethal, false)
  run(1)
  // After drag the strike still deals 21 damage normally, 11 shielded.
  assert.equal(p.hull, 4)
  assert.equal(p.respawn, 0)
})
