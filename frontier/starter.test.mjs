import test from 'node:test'
import { runBay } from './bay.mjs'
import { deposit, inventory } from './yards.mjs'
import assert from 'node:assert/strict'
import { addPlayer, createWorld, step, target } from './sim.mjs'
import { universe } from './scales.mjs'
import { attach, fittingSite } from './refit.mjs'
import { billOf, missingTools, tugPerformance } from './parts.mjs'
import { commitLayout, partsGuide } from './modules.mjs'
import { encodeRealm, decodeRealm } from './storage.mjs'
import { deliver, runWorks, receiveTow } from './economy.mjs'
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
  receiveTow(g,sale)
  const s=g.stars[0]
  assert.deepEqual(s.flow.source,{...sale.source,towed:true,arrived:g.clock})
  assert.ok(!w.rocks.some(r=>r.id===sale.source.id))
  assert.equal(s.yard.plate,0)
  assert.ok(!latch(g,p))
  g.clock=s.flow.end
  assert.equal(runWorks(g).kind,'frame')
  assert.equal(s.yard.frame,0)
  g.clock=s.flow.end
  runWorks(g)
  assert.ok(latch(g,p))
  assert.equal(runWorks(g).kind,'plate')
  g.clock=s.flow.end
  assert.equal(runWorks(g).kind,'frame')
  g.clock=s.flow.end
  runWorks(g)
  assert.ok(undock(g,p))
  assert.equal(attach(g,fittingSite(g),'cargo',-1,0),'')
  assert.equal(g.stars[0].yard.frame,0)
  assert.ok(g.tug.refitted && tugPerformance(g.tug.layout).rack)
})


test('finished stock is exclusive, both chains resume at the exact shift after a save',()=>{
  const g=universe(), bay=g.tug.bay
  const stock=b=>b.lines.map(l=>l.stock)
  assert.deepEqual(stock(bay),[1,1])
  assert.equal(attach(g,fittingSite(g),'tractor',-1,0),'')
  assert.deepEqual(stock(bay),[1,0])
  assert.equal(attach(g,fittingSite(g),'laser',1,0),'')
  runBay(bay,360)
  assert.deepEqual(stock(bay),[0,0])
  bay.launched=true
  runBay(bay,120)
  assert.equal(bay.lines[0].bin.wafer,3)
  assert.equal(bay.lines[1].bin.plate,3)
  const copy=decodeRealm(encodeRealm(g)).tug.bay
  runBay(copy,120)
  assert.equal(copy.lines[0].bin.controller,1)
  assert.equal(copy.lines[1].bin.motor,1)
  runBay(copy,119)
  assert.deepEqual(stock(copy),[0,0])
  runBay(copy)
  assert.deepEqual(stock(copy),[1,1])
  runBay(bay,240)
  assert.deepEqual(copy,bay)
  runBay(copy,3600)
  assert.deepEqual(copy,bay)
  for(const line of copy.lines) assert.ok(line.bin.copper===0 && !line.active)
})

test('a drive can use a pressed frame and a real coil. The next recipe tracks the missing ore',()=>{
  const g=universe(), s=g.stars[0], y=inventory(g)
  deposit(g,s,'frame')
  assert.equal(partsGuide(g,'drive').mineral,'copper')
  assert.match(attach(g,fittingSite(g),'drive',-1,0),/copper/)
  assert.equal(y.frame,1)
  deposit(g,s,'copper')
  assert.equal(attach(g,fittingSite(g),'drive',-1,0),'')
  assert.deepEqual([y.plate,y.frame,y.coil,y.copper],[1,0,1,0])
  g.tug.tracking='mining'
  assert.equal(partsGuide(g).mineral,'silica')
  deposit(g,s,'silica')
  assert.equal(partsGuide(g).mineral,'')
  assert.equal(attach(g,fittingSite(g),'mining',0,1),'')
  assert.equal(g.tug.tracking,undefined)
  assert.equal(tugPerformance(g.tug.layout).cutter,true)
  assert.deepEqual([y.wafer,y.coil],[1,0])
})
