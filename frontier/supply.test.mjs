import { stationPlan } from './station.mjs'
import test from 'node:test'
import assert from 'node:assert/strict'
import { addPlayer, createWorld, ensureFrontier, step, target } from './sim.mjs'
import { minePlan, commissionMine, runSupply } from './supply.mjs'
import { universe } from './scales.mjs'
import { inventory, deposit } from './yards.mjs'
import { runBay } from './bay.mjs'
import { runWorks } from './economy.mjs'
import { encodeRealm, decodeRealm } from './storage.mjs'

function factory(){
  const g=universe(), w=createWorld()
  addPlayer(w,'local','Rook')
  w.line.industrial=true
  g.tug.bay.launched=true
  inventory(g)
  g.stars[0].station=[...stationPlan(g.stars[0]),{x:-1,y:2,kind:'sorter'},{x:0,y:2,kind:'sorter'}]
  return {g,w}
}
function tick(g,w,n){
  for(let i=0;i<n;i++){
    g.clock++
    runBay(g.tug.bay)
    runWorks(g)
    runSupply(g,w)
  }
}

test('the factory ships three orders, reuses its offcuts and brings back real ore',()=>{
  let {g,w}=factory()
  let s=g.stars[0]
  deposit(g,s,'frame',4)
  assert.equal(minePlan(g,w).mineral,'copper')
  deposit(g,s,'copper')
  assert.equal(commissionMine(g,w,w.players[0]),false)
  tick(g,w,330)
  assert.equal(commissionMine(g,w,w.players[0]),true)
  assert.equal(commissionMine(g,w,w.players[0]),false)
  assert.deepEqual([s.yard.frame,s.yard.coil],[3,1])
  assert.deepEqual(g.tug.bay.lines.map(l=>l.stock),[0,0])
  tick(g,w,190)
  assert.equal(w.line.phase,'outbound')
  w=JSON.parse(JSON.stringify(w))
  g=decodeRealm(encodeRealm(g))
  s=g.stars[0]
  tick(g,w,200)
  assert.equal(w.stage,1)
  assert.equal(w.npcs[0].distress,false)
  assert.equal(s.yard.copper,0)
  tick(g,w,180)
  assert.equal(s.infeed[0].input,'copper')
  assert.equal(minePlan(g,w).mineral,'silica')
  deposit(g,s,'silica')
  tick(g,w,640)
  assert.equal(commissionMine(g,w,w.players[0]),true)
  tick(g,w,711)
  assert.equal(w.stage,2)
  assert.equal(s.infeed[0].input,'silica')
  tick(g,w,320)
  assert.equal(commissionMine(g,w,w.players[0]),true)
  assert.equal(s.yard.frame,1) // Four trace iron grains yielded one extra frame.
  // A repeat pickup can already be outbound while the furnace works.
  for(let i=0;i<1500 && !s.infeed.some(l=>l.input==='ferrite');i++) tick(g,w,1)
  assert.equal(w.stage,3)
  assert.equal(s.infeed[0].input,'ferrite')
  assert.equal(w.players[0].credits,150)
  assert.equal(w.events.filter(e=>e.type==='link').length,3)
  assert.equal(w.line.loads,5)
  assert.equal(minePlan(g,w),null)
  tick(g,w,3000)
  assert.ok(w.line.loads>=7)
  assert.equal(w.players[0].credits,150)
})

test('inactive bins stop dispatches, a paid mine jumps ahead of repeat pickups',()=>{
  const {g,w}=factory(),y=g.stars[0].yard
  Object.assign(y,{frame:2,coil:1,controller:1})
  assert.ok(commissionMine(g,w,w.players[0]))
  tick(g,w,880)
  assert.equal(w.line.phase,'outbound')
  assert.ok(commissionMine(g,w,w.players[0]))
  assert.equal(w.line.target,1)
  assert.equal(w.line.order.target,2)
  tick(g,w,1100)
  assert.equal(w.stage,2)
  Object.assign(y,{coil:24,copper:24,silica:24,wafer:24})
  const before=w.line.loads
  tick(g,w,1100)
  assert.equal(w.line.phase,'waiting')
  assert.equal(w.line.loads,before)
  y.silica=23
  tick(g,w,500)
  assert.equal(y.silica,23)
  assert.equal(g.stars[0].infeed[0].input,'silica')
  assert.equal(w.line.loads,before+1)
})

test('a saved tow becomes a prepaid order without moving the ship or duplicating rewards',()=>{
  const {g,w}=factory(),p=w.players[0]
  delete w.line
  p.tow='legacy'
  w.rocks.push({kind:'coil',id:p.tow,x:p.x,y:p.y})
  ensureFrontier(w,true)
  assert.equal(w.line.duration,120)
  assert.equal(p.tow,null)
  assert.equal(target(w,p).kind,'rock')
  tick(g,w,300)
  ensureFrontier(w)
  tick(g,w,1000)
  assert.equal(p.credits,50)
  assert.equal(w.stage,1)
  assert.equal(w.history.filter(h=>h.line.includes('restored Cinder')).length,1)
})

test('an ore sale never spawns cargo or silently buys a mine',()=>{
  const {w}=factory(), p=w.players[0]
  for(let i=0;i<100;i++) step(w,{local:{action:true}})
  for(let i=0;i<130;i++) step(w,{local:{brake:true}})
  assert.equal(p.credits,12)
  assert.equal(w.line.phase,'waiting')
  assert.ok(!w.rocks.some(r=>r.kind==='coil'))
})

test('a bin filled during flight takes overflow without stranding the builder',()=>{
  const {g,w}=factory(),s=g.stars[0]
  Object.assign(s.yard,{frame:2,coil:1,controller:1})
  assert.ok(commissionMine(g,w,w.players[0]))
  tick(g,w,569)
  Object.assign(s.yard,{coil:24,copper:24})
  tick(g,w,1)
  assert.equal(s.yard.copper,24)
  assert.equal(s.overflow.copper,1)
  assert.ok(commissionMine(g,w,w.players[0]))
  tick(g,w,690)
  assert.equal(s.infeed[0].input,'silica')
})

test('pilots who finished the old corridor inherit all three working mines',()=>{
  const {g,w}=factory()
  delete w.line
  w.stage=3
  w.need=0
  for(const site of w.stations) site.online=true
  ensureFrontier(w,true)
  tick(g,w,3000)
  assert.ok(w.line.loads>=3)
  assert.equal(w.players[0].credits,0)
})
