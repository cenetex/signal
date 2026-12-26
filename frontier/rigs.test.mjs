import { test } from 'node:test'
import assert from 'node:assert/strict'
import { universe } from './scales.mjs'
import { runWorks, deliver, receiveTow } from './economy.mjs'
import { yardOrder, yardView, inventory, deposit, advanceYards } from './yards.mjs'
import { commitLayout, assess, tugPerformance } from './modules.mjs'
import { dock, registerFleet, latch, undock } from './descent.mjs'
import { flyField } from './range.mjs'
import { decodeRealm, encodeRealm } from './storage.mjs'
import { factoryStatus } from './factory.mjs'
import { checkLayout } from './parts.mjs'

test('an old edited port powers up in place and a real cut becomes a tug part',()=>{
  const g=universe(), s=g.stars[0]
  const saved=[{kind:'hub',x:0,y:0},{kind:'drill',x:1,y:0},
    {kind:'slipway',x:-1,y:0},{kind:'workshop',x:0,y:1}]
  s.station=structuredClone(saved)
  registerFleet(g)
  registerFleet(g)
  assert.deepEqual(s.station.slice(0,4),saved)
  assert.equal(checkLayout(s.station,true),'')
  assert.equal(factoryStatus(s.station),'')
  deliver(g,'ore')
  const p={x:192,y:0}
  assert.ok(latch(g,p))
  assert.deepEqual(g.helms[0].ship.layout,s.station)
  assert.equal(g.helms[0].ship.anchored,true)
  assert.equal(runWorks(g).kind,'plate')
  const copy=decodeRealm(encodeRealm(g))
  const f=copy.helms[0]
  assert.equal(f.rocks.find(a=>a.id===f.anchorRock.id),f.anchorRock)
  assert.equal(f.anchorRock.ore,6)
  copy.clock=copy.stars[0].flow.end
  assert.equal(runWorks(copy).kind,'frame')
  flyField(f,{thrust:1})
  assert.ok(!f.ship.anchored && f.ship.vx>0)
  copy.clock=500
  runWorks(copy)
  assert.equal(inventory(copy).ferrite,0)
  assert.ok(undock(copy,p))
  const layout=[...copy.tug.layout,{x:-1,y:0,kind:'frame'}]
  assert.equal(assess(copy,layout,'tug').reason,'')
  assert.match(commitLayout(copy,layout,'tug'),/refitted/)
  assert.equal(inventory(copy).frame,0)
  assert.ok(tugPerformance(layout).thrust<100)
  assert.equal(assess(copy,[...layout,{x:1,y:0,kind:'frame'}],'tug').reason,'Press a frame first')
  assert.deepEqual(dock(copy).layout,s.station)
})

test('welded structure fits once and cancellation returns the same class of frame',()=>{
  const g=universe(), s=g.stars[0]
  deliver(g,'ore')
  deposit(g,s,'frame',7)
  assert.equal(yardView(g).weld.cost,7)
  yardOrder(g,'weld')
  assert.equal(s.yard.frame,0)
  assert.equal(s.frames[1],1)
  assert.equal(yardOrder(g,'weld'),'No frames ready')
  yardOrder(g,'warship')
  assert.equal(s.frames[1],0)
  assert.equal(s.yard.job.fitted.frame,5)
  yardOrder(g,'cancel')
  assert.equal(s.frames[1],1)
  assert.equal(s.yard.frame,0)
  yardOrder(g,'warship')
  Object.assign(s.yard,{motor:4,controller:4})
  for(let i=0;i<8;i++){g.turn++;advanceYards(g)}
  assert.equal(g.ships[1].level,2)
  assert.equal(s.frames[1],0)
  g.ships[1].layout=g.ships[0].layout
  deposit(g,s,'frame',4)
  assert.equal(yardView(g).weld.cost,4)
  yardOrder(g,'weld')
  assert.equal(s.frames[1],1)
  assert.equal(s.yard.frame,0)
  g.helms=[{level:2}]
  s.frames[1]=7
  yardOrder(g,'weld')
  assert.deepEqual(s.frames,{1:0,2:1})
})

test('a refinery can shed its industry, fly as a carrier, then fit its machinery again',()=>{
  const g=universe(), s=g.stars[0]
  deliver(g,'ore')
  latch(g,{x:192,y:0})
  const f=g.helms[0], full=f.ship.layout
  const bare=[{x:0,y:0,kind:'hub'},{x:-1,y:0,kind:'drive'},{x:1,y:0,kind:'hangar'}]
  const speed=assess(g,full).thrust
  assert.ok(assess(g,bare).thrust>speed)
  assert.match(commitLayout(g,bare),/rebuilt/)
  assert.equal(f.ship.anchored,false)
  assert.equal(f.anchorRock,null)
  assert.deepEqual(f.ship.layout,s.station)
  assert.deepEqual(f.ship.layout,g.ships[0].layout)
  assert.match(yardOrder(g,'warship'),/slipway/)
  deposit(g,s,'ferrite')
  assert.equal(runWorks(g),undefined)
  assert.equal(s.yard.ferrite,1)
  Object.assign(s.yard,{frame:5,motor:6,controller:2})
  assert.match(commitLayout(g,full),/rebuilt/)
  // Salvaged ingots reach the newly fitted press before fresh ore.
  assert.equal(runWorks(g).kind,'frame')
  g.clock=s.flow.end
  assert.equal(runWorks(g).kind,'plate')
})

test('a second tow waits through a reload and a refit returns the first lot exactly once',()=>{
  let g=universe()
  deliver(g,'ore')
  latch(g,{x:192,y:0})
  const rig=g.helms[0].ship, full=[...rig.layout,{x:-1,y:2,kind:'sorter'},{x:0,y:2,kind:'sorter'}]
  rig.anchored=false
  const load=(id,mineral)=>({mineral,source:{id,r:11,x:55,y:8,angle:0}})
  receiveTow(g,load('cut1','copper'))
  receiveTow(g,load('cut2','silica'))
  assert.equal(g.stars[0].flow.source.id,'cut1')
  const bare=[{x:0,y:0,kind:'hub'},{x:-1,y:0,kind:'drive'},{x:1,y:0,kind:'hangar'}]
  assert.match(commitLayout(g,bare),/rebuilt/)
  g=decodeRealm(encodeRealm(g))
  const s=g.stars[0]
  assert.deepEqual(s.infeed.map(l=>l.source.id),['cut1','cut2'])
  g.clock=400
  assert.equal(runWorks(g),undefined)
  Object.assign(s.yard,{frame:7,motor:6,controller:2,plate:0,coil:0,wafer:0})
  assert.match(commitLayout(g,full),/rebuilt/)
  assert.equal(runWorks(g).source.id,'cut1')
  g.clock=s.flow.end
  assert.equal(runWorks(g).source.id,'cut2')
  assert.deepEqual([s.yard.coil,s.yard.wafer],[2,0])
  g.clock=s.flow.end
  runWorks(g)
  assert.deepEqual([s.yard.coil,s.yard.wafer,s.infeed.length],[2,2,0])
})
