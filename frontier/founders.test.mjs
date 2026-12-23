import assert from 'node:assert/strict'
import test from 'node:test'
import { addPlayer, createWorld, ensureFrontier, INTAKE, orePrice, removePlayer, step, target } from './sim.mjs'

// Exercise the same input stream used on the wire. No teleports, mission
// flags, NPC commands or material gifts on this route.
function expedition() {
  const w = createWorld()
  const p = addPlayer(w, 'rook', 'Rook')
  const site = w.sites[0]
  const home = w.stations[site.parent]
  const seen = []
  const run = (ticks, input) => {
    for (let i = 0; i < ticks; i++) {
      step(w, { rook: input })
      for (const e of w.events) if (e.tick === w.tick) seen.push(e)
    }
  }
  function flyTo(goal) {
    for (let i = 0; i < 800; i++) {
      const x = goal.x - p.x, y = goal.y - p.y
      const d = Math.hypot(x, y)
      if (d < 20) break
      run(1, { x: x / d, y: y / d })
    }
    run(30, { brake: true })
    assert.ok(Math.hypot(goal.x - p.x, goal.y - p.y) < 35, 'missed ' + JSON.stringify(goal))
  }
  function load(kind, ticks = 1) {
    assert.equal(target(w, p)?.kind, kind)
    run(ticks, { action: true })
    assert.equal(w.rocks.find(a => a.id === p.tow)?.kind, kind === 'rock' ? 'ore' : kind)
  }
  function press(point) {
    flyTo(point)
    load('rock', 130)
    flyTo(home)
    assert.equal(p.tow, null)
    const frame = target(w, p)
    assert.equal(frame.kind, 'frame')
    assert.equal(frame.siteId, site.id)
    load('frame')
  }
  load('rock', 78)
  flyTo(w.stations[0])
  load('coil')
  flyTo(home)
  assert.equal(site.discovered, false)
  flyTo(site)
  assert.equal(site.discovered, true)
  const discoveries = seen.filter(e => e.type === 'discovery')
  assert.equal(discoveries.length, 1)
  assert.equal(discoveries[0].siteId, site.id)
  press({ x: 1107, y: -684 })
  return { w, p, site, home, press, run, flyTo, seen }
}

test('tow frames from Cinder, then watch GULL-7 finish and supply Haven', () => {
  const { w, p, site, press, run, flyTo, seen } = expedition()
  const owner = w.npcs.find(n => n.id === site.owner)
  assert.equal(site.built, 0)
  flyTo(site)
  assert.equal(site.built, 1)
  assert.equal(site.online, false)
  assert.equal(p.signal, 1)
  press({ x: 1018, y: -469 })
  flyTo(site)
  assert.equal(site.built, 2)
  assert.equal(site.online, false)
  run(2300, { brake: true })
  assert.equal(site.built, 3)
  assert.ok(site.online)
  assert.equal(w.stage, 1)
  assert.equal(w.sites[1].discovered, false)
  assert.equal(w.rocks.some(a => a.siteId === site.id), false)
  for (const type of ['fabrication', 'build', 'founded', 'trade']) {
    assert.ok(seen.some(e => e.type === type && e.siteId === site.id && e.playerId === owner.id), type)
  }
  assert.equal(site.stock, 1)
  assert.equal(site.surveyor, 'Rook')
  assert.deepEqual(site.builders, ['Rook', 'Rook', 'GULL-7'])
  assert.equal(p.bonds[site.owner].trust, 5)
  assert.equal(orePrice(site, p), 40)
  assert.equal(orePrice(site), 30)
  run(1800, { brake: true })
  assert.equal(site.stock, 0)
  assert.equal(orePrice(site), 36)
})

test('a dropped frame returns to the press even if the founder is incapacitated', () => {
  const { w, p, home, site, run } = expedition()
  const frame = w.rocks.find(r => r.id === p.tow)
  run(170, { x: 0.38, y: -0.92 })
  const fromPress = () => Math.hypot(frame.x - home.x, frame.y - home.y)
  assert.ok(fromPress() > 400)
  removePlayer(w, p.id)
  w.npcs[0].respawn = 30
  run(650)
  assert.ok(fromPress() <= INTAKE)
  assert.equal(site.built, 0)
  assert.equal(w.rocks.filter(a => a.siteId === site.id).length, 1)
})

test('legacy saves gain the two sites exactly once, with no premature discoveries', () => {
  const w = createWorld()
  delete w.sites
  for (const n of w.npcs) delete n.job
  const p = addPlayer(w, 'pilot', 'Pilot')
  p.x = 1190
  p.y = -1020
  step(w)
  assert.equal(w.sites.length, 2)
  assert.ok(w.npcs.every(n => n.job))
  assert.ok(w.sites.every(site => !site.discovered))
  w.sites[0].stock = 3
  ensureFrontier(w)
  assert.equal(w.sites[0].stock, 3)
})

test('market pays the pre-delivery shortage price plus the pilot relationship', () => {
  const w = createWorld()
  const p = addPlayer(w, 'pilot', 'Pilot')
  const site = w.sites[1]
  Object.assign(site, { discovered: true, built: 3, online: true })
  p.x = site.x
  p.y = site.y
  p.bonds = { [site.owner]: { trust: 2 } }
  assert.equal(orePrice(site, p), 40)
  for (const trust of [2, -3]) {
    p.bonds[site.owner].trust = trust
    const ore = w.rocks.pop()
    Object.assign(ore, { x: p.x, y: p.y, kind: 'ore', r: 11 })
    w.rocks.push(ore)
    p.tow = ore.id
    step(w)
    assert.equal(p.tow, null)
  }
  assert.equal(p.credits, 40 + 24)
  assert.equal(site.stock, 2)
  assert.equal(w.stock, 0)
  assert.equal(w.delivered, 2)
})

test('an ore strike retains its thrower in hit and death records', () => {
  const w = createWorld()
  addPlayer(w, 'pilot', 'Pilot')
  const victim = addPlayer(w, 'victim', 'Victim')
  Object.assign(victim, { x: 520, y: 0, hull: 10 })
  for (let i = 0; i < 140; i++) step(w, { pilot: { action: i < 95 || i === 96 } })
  for (const type of ['hit', 'death']) {
    const e = w.events.find(e => e.type === type && e.playerId === victim.id)
    assert.equal(e.throwerId, 'pilot')
  }
})
