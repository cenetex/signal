import assert from 'node:assert/strict'
import test from 'node:test'
import { postalWorld, step, target, MAIL_FEE, MAIL_LEGS, ensureFrontier, removePlayer, addPlayer, express } from './sim.mjs'
import { postalRoute, postalGuide, letters } from './pilotage.mjs'

const mail = w => w.rocks.filter(a => a.kind === 'mail')
test('four real crossings open a bidirectional freight lane, saving after each leg', () => {
  let w = postalWorld()
  assert.equal(letters.length, MAIL_LEGS)
  for (let n = 0; n < MAIL_LEGS; n++) {
    const p = w.players[0], to = w.sites[1 - n % 2]
    const job = postalRoute(w, p, '')
    assert.equal(mail(w).length, 1)
    assert.equal(job.to, to)
    assert.equal(target(w, p), job.parcel)
    assert.equal(postalGuide(w, p, job, target(w, p), true, MAIL_FEE).verb, 'Tow')
    step(w, {local: {action:true}})
    assert.equal(p.tow, job.parcel.id)
    assert.equal(postalRoute(w, p, 'haven').carrier, p)
    for (let i = 0; i < 820; i++) {
      const x = to.x - p.x, y = to.y - p.y, d = Math.hypot(x, y)
      if (d < 18) break
      step(w, {local:{x:x/d, y:y/d}})
    }
    for (let i = 0; i < 35; i++) step(w, {local:{brake:true}})
    assert.equal(p.tow, null)
    assert.equal(p.credits, MAIL_FEE * (n+1))
    assert.equal(w.post.length, n+1)
    assert.equal(w.post[n].by, p.name)
    w = ensureFrontier(JSON.parse(JSON.stringify(w)))
  }
  assert.equal(mail(w).length, 0)
  assert.equal(w.players[0].bonds.npc2.trust, 2)
  assert.equal(w.players[0].bonds.npc1.trust, 2)
  assert.match(w.history.at(-1).line, /express lane is open/)
  const [a,b] = w.sites
  const ship = {x:(a.x+b.x)/2, y:(a.y+b.y)/2, vx:150, vy:168, tow:'ore'}
  assert.ok(express(w, ship))
  assert.ok(express(w, {...ship, vx:-150, vy:-168}))
  assert.ok(!express(w, {...ship, x:ship.x+240}))
  assert.ok(!express(w, {...ship, vx:-150}))
  assert.ok(!express(w, {...ship, tow:null}))
  assert.ok(!express({...w, post:w.post.slice(1)}, ship))
})

test('a lost letter returns to its sender, never cashing out at Prospect', () => {
  const w = postalWorld(), p = w.players[0], letter = mail(w)[0]
  step(w, {local:{action:true}})
  Object.assign(p, {x:0, y:0})
  Object.assign(letter, {x:0, y:0})
  step(w)
  assert.equal(p.tow, letter.id)
  assert.equal(p.credits, 0)
  removePlayer(w, p.id)
  for (let i=0; i<1200; i++) step(w)
  assert.ok(Math.hypot(letter.x-w.sites[0].x, letter.y-w.sites[0].y)<92)
  assert.equal(w.post.length, 0)
  assert.equal(mail(w).length, 1)
})

test('old sectors issue one letter, contested pickup has one courier', () => {
  const w = postalWorld()
  delete w.post
  w.rocks = w.rocks.filter(a=>a.kind!=='mail')
  ensureFrontier(w)
  ensureFrontier(w)
  const q = addPlayer(w,'other','Otter')
  Object.assign(q,{x:w.sites[0].x, y:w.sites[0].y})
  step(w,{local:{action:true},other:{action:true}})
  assert.equal(mail(w).length, 1)
  assert.equal(q.tow, null)
  assert.equal(postalRoute(w,q,'mail').carrier,w.players[0])
  assert.equal(postalRoute(w,q,''),null)
})

test('a mined cross-market load reaches express speed and earns the freight premium', () => {
  const w = postalWorld(), p = w.players[0]
  w.post = Array.from({length:4},()=>({by:'Kestrel',tick:0}))
  w.rocks = w.rocks.filter(r=>r.kind!=='mail')
  const fly = (input,n=1) => { for(let i=0;i<n;i++) step(w,{local:input}) }
  let peak=0
  function approach(point) {
    for (let i=0;i<900;i++) {
      const x=point.x-p.x, y=point.y-p.y, d=Math.hypot(x,y)
      if (d < 18) break
      fly({x:x/d,y:y/d})
      peak=Math.max(peak,Math.hypot(p.vx,p.vy))
    }
    fly({brake:true},35)
  }
  fly({brake:true},180)
  const seam=w.rocks.find(r=>r.origin==='haven')
  assert.ok(seam)
  approach(seam)
  fly({action:true},100)
  const item=w.rocks.find(a=>a.id===p.tow)
  assert.equal(item.origin,'haven')
  approach(w.sites[1])
  assert.equal(peak>290,true)
  assert.equal(p.credits,60)
  assert.equal(w.sites[1].stock,1)
  assert.equal(p.tow,null)
})
