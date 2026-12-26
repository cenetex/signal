import test from 'node:test'
import assert from 'node:assert/strict'
import { attach, fittingSite } from './refit.mjs'
import { universe } from './scales.mjs'
import { commission, inventory } from './yards.mjs'
import { dock, latch, undock, registerFleet } from './descent.mjs'
import { deliver, runWorks } from './economy.mjs'
import { decodeRealm, encodeRealm } from './storage.mjs'
import { commitLayout } from './modules.mjs'

test('snap spends one finished frame and rejects stale joints after a refit',()=>{
  const g=universe(), y=inventory(g), site=fittingSite(g)
  assert.equal(attach(g,site,'frame',-1,0),'Press a frame first')
  y.frame=2
  assert.match(attach(g,site,'frame',-2,0),/Connect/)
  assert.equal(attach(g,site,'frame',-1,0),'')
  assert.equal(attach(g,site,'frame',1,0),'Hull changed')
  assert.equal(y.frame,1)
  const copy=decodeRealm(encodeRealm(g))
  assert.deepEqual(copy.tug.layout,[{x:0,y:0,kind:'bridge'},{x:-1,y:0,kind:'frame'}])
  assert.equal(inventory(copy).frame,1)
})

test('the piloted refinery and its dock retain the same installed hex',()=>{
  const g=universe(),p={x:192,y:0}
  deliver(g,'ore')
  const tug=fittingSite(g)
  latch(g,p)
  inventory(g).frame=1
  assert.equal(attach(g,tug,'frame',0,-1),'Hull changed')
  assert.equal(attach(g,fittingSite(g),'cargo',0,-1),'')
  assert.equal(inventory(g).frame,0)
  assert.deepEqual(g.helms[0].ship.layout,g.stars[0].station)
  undock(g,p)
  assert.equal(dock(g).layout.at(-1).kind,'cargo')
  assert.equal(g.tug.layout.length,1)
})

test('one in-flight addition preserves freight and motion without allowing remote rebuilds',()=>{
  const g=universe()
  commission(g,g.stars[0],{name:'Carrier',level:1,capacity:48})
  latch(g,dock(g))
  const f=g.helms[0],site=fittingSite(g)
  Object.assign(f.ship,{x:1600,vx:123})
  f.cargo=2
  inventory(g).motor=1
  const moved=site.layout.map(p=>p.kind==='frame'?{...p,x:0,y:1}:p)
  assert.equal(commitLayout(g,[...moved,{kind:'drive',x:0,y:-1}],null,true),'Return to exchange')
  assert.equal(attach(g,site,'drive',0,-1),'')
  assert.equal(inventory(g).motor,0)
  assert.deepEqual(f.ship.layout,g.ships[0].layout)
  assert.deepEqual([f.ship.vx,f.ship.x,f.cargo],[123,1600,2])
})

test('a legacy rig gets one iron sorter, then extends the line without changing a running batch',()=>{
  const g=universe()
  deliver(g,'ore')
  const hull=g.ships[0], s=g.stars[0]
  hull.layout=hull.layout.filter(p=>p.kind!=='sorter')
  delete hull.sortersInstalled
  registerFleet(g)
  registerFleet(g)
  assert.equal(hull.modules.filter(k=>k==='sorter').length,1)
  assert.ok(latch(g,dock(g)))
  const batch=runWorks(g)
  assert.equal(batch.filters.length,1)
  inventory(g).frame=2
  const add=(x,y)=>attach(g,fittingSite(g),'sorter',x,y)
  assert.match(add(2,0),/Connect sorters/)
  assert.equal(add(-1,2),'')
  assert.equal(add(0,2),'')
  assert.match(add(1,2),/All three/)
  assert.equal(inventory(g).frame,0)
  assert.equal(s.flow,batch)
  assert.equal(s.flow.filters.length,1)
  const copy=decodeRealm(encodeRealm(g))
  assert.equal(fittingSite(copy).layout.filter(p=>p.kind==='sorter').length,3)
  assert.equal(copy.stars[0].flow.filters.length,1)
  copy.clock=batch.end
  runWorks(copy)
  assert.deepEqual(copy.stars[0].grit,{ferrite:0})
  copy.clock+=400
  assert.equal(runWorks(copy).filters.length,3)
})
