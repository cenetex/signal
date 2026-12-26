import assert from 'node:assert/strict'
import test from 'node:test'
import { boulder, excavate } from './voxel.mjs'
import { createWorld, addPlayer, ensureFrontier, step, target } from './sim.mjs'

test('voxel cuts expose fresh metal, leaving the shared original intact',()=>{
  for(let seed=0;seed<24;seed++){
    const solid=boulder(seed), size=solid.cells.size
    const half=excavate(solid,seed,6,1.3,seed*0.45)
    const deep=excavate(solid,seed,11,1.3,seed*0.45)
    assert.ok(size>half.cells.size && half.cells.size>deep.cells.size)
    assert.ok(deep.cells.size>size*0.8)
    assert.ok(deep.shell.some(c=>c.metal && c.hot))
    assert.ok(solid.shell.every(c=>c.faces.length && !c.hot))
    assert.equal(solid.cells.size,size)
  }
})

test('waiting at launch leaves the first body in reach',()=>{
  const w=createWorld(), p=addPlayer(w,'local','Kestrel')
  const first=target(w,p)
  for(let i=0;i<2100;i++) step(w)
  assert.equal(target(w,p),first)
  assert.equal(p.x,192)
  assert.equal(p.y,0)
})

test('adding the belt to an old save avoids existing pilots and never respawns mined rocks',()=>{
  const w=createWorld()
  const p=addPlayer(w,'local','Kestrel')
  const body=w.rocks.pop()
  delete w.belt
  p.x=body.x
  p.y=body.y
  const old=w.rocks.length
  ensureFrontier(w)
  assert.equal(w.rocks.length,old)
  p.x=192
  p.y=0
  ensureFrontier(w)
  assert.equal(w.rocks.length,old)
})

test('a cut survives a reload, then yields exactly two towable ore fragments',()=>{
  const w=createWorld()
  const p=addPlayer(w,'local','Kestrel')
  const rock=target(w,p)
  const mine=world=>step(world,{local:{action:true}})
  for(let i=0;i<38;i++) mine(w)
  const copy=JSON.parse(JSON.stringify(w))
  assert.equal(copy.rocks[0].cutPose,0)
  assert.equal(copy.rocks[0].cut,Math.PI)
  for(let i=0;i<42;i++){mine(w);mine(copy)}
  assert.deepEqual(copy,w)
  assert.equal(w.rocks.filter(a=>a.kind==='ore').length,2)
  assert.equal(w.events.find(e=>e.type==='break').radius,rock.r)
})
