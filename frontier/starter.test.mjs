import test from 'node:test'
import assert from 'node:assert/strict'
import { addPlayer, createWorld, step, target } from './sim.mjs'
import { universe } from './scales.mjs'
import { attach, fittingSite } from './refit.mjs'
import { billOf, missingTools, tugPerformance } from './parts.mjs'
import { commitLayout } from './modules.mjs'
import { encodeRealm, decodeRealm } from './storage.mjs'
import { deliver, runWorks } from './economy.mjs'
import { latch, undock } from './descent.mjs'

function flight(){
  const w=createWorld(), p=addPlayer(w,'local','Rook')
  function fire(g,steps=120){
    p.handling=tugPerformance(g.tug.layout)
    for(let i=0;i<steps;i++) step(w,{local:{action:true}})
    step(w,{})
  }
  return {w,p,fire}
}

test('a pod cannot cut, a laser can cut, only a tractor can latch',()=>{
  let g=universe()
  const {w,p,fire}=flight()
  const rock=target(w,p), hp=rock.hp
  fire(g)
  assert.equal(rock.hp,hp)
  assert.equal(attach(g,fittingSite(g),'laser',1,0),'')
  g=decodeRealm(encodeRealm(g))
  assert.deepEqual(missingTools(g.tug.layout).map(t=>t.kind),['tractor'])
  assert.match(attach(g,fittingSite(g),'laser',-1,0),/One Mining laser/)
  fire(g)
  assert.equal(target(w,p).kind,'ore')
  assert.equal(p.beam,null)
  assert.equal(p.tow,null)
  fire(g,1)
  assert.equal(p.tow,null)
  assert.equal(attach(g,fittingSite(g),'tractor',-1,0),'')
  fire(g,1)
  assert.ok(p.tow)
  const bare=g.tug.layout.slice(0,1)
  assert.match(commitLayout(g,bare,'tug'),/Keep/)
  assert.deepEqual(billOf(bare,0,g.tug.layout).salvage,{})
  assert.ok(tugPerformance(bare,true).laser && tugPerformance(bare,true).tractor)
})

test('the kit can be fitted in either order, then a real cut powers the first rack',()=>{
  const g=universe(), {p,w,fire}=flight()
  assert.equal(attach(g,fittingSite(g),'tractor',0,1),'')
  fire(g,1)
  assert.equal(p.beam,null)
  assert.equal(attach(g,fittingSite(g),'laser',1,0),'')
  assert.ok(!g.tug.refitted)
  assert.equal(attach(g,fittingSite(g),'cargo',-1,0),'Press a frame first')
  fire(g)
  assert.ok(p.tow)
  for(let i=0;i<150 && p.tow;i++) step(w,{local:{brake:true}})
  const sale=w.events.find(e=>e.type==='sell' && e.playerId===p.id)
  assert.ok(sale)
  deliver(g,'ore',1,sale.mineral)
  assert.ok(latch(g,p))
  assert.equal(runWorks(g).kind,'plate')
  g.clock+=50
  assert.equal(runWorks(g).kind,'frame')
  assert.ok(undock(g,p))
  assert.equal(attach(g,fittingSite(g),'cargo',-1,0),'')
  assert.equal(g.stars[0].yard.frame,0)
  assert.ok(g.tug.refitted && tugPerformance(g.tug.layout).rack)
})
