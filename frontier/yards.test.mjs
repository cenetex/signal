import test from 'node:test'
import assert from 'node:assert/strict'
import { universe, enter } from './scales.mjs'
import { inventory, deposit, shortage, craft, producePart, startProject, yardView, yardOrder, supplyYard, advanceYards, finishYard, receiveFreight } from './yards.mjs'

const copy=g=>JSON.parse(JSON.stringify(g))
function load(g,manifest){
  for(const [key,n] of Object.entries(manifest)) assert.equal(deposit(g,g.stars[g.location],key,n),n)
}
function shift(g,n=1,canLaunch){
  for(let i=0;i<n;i++) {
    g.turn++
    advanceYards(g,canLaunch)
  }
}
function carrier(g){
  startProject(g,1)
  assert.match(supplyYard(g,'ore'),/Carrier .* launched/)
}

test('only the Prospect derelict starts six parts ahead, and one repair tow launches it',()=>{
  const g=universe(), before=copy(g)
  assert.equal(yardView(g).level,undefined)
  assert.match(yardOrder(g,'warship'),/carrier first/)
  assert.equal(startProject(g,3),'')
  yardOrder(g,'invalid')
  assert.deepEqual(g,before)
  yardOrder(g,'carrier')
  const s=g.stars[0], y=s.yard
  assert.equal(yardView(g).progress,6/7)
  assert.equal(advanceYards(g),'')
  assert.equal(shortage(g),'ferrite')
  yardOrder(g,'cancel')
  assert.deepEqual([y.frame,y.motor,y.controller],[0,0,0])
  carrier(g)
  assert.equal(s.stock,before.stars[0].stock)
  assert.equal(y.ferrite+y.plate+y.frame,0)
  assert.equal(y.job,null)
  assert.deepEqual([g.ships[0].level,g.ships[0].capacity],[1,48])
  assert.ok(g.ships[0].modules.includes('hangar'))
  shift(g,5)
  assert.equal(g.ships.length,1)
  yardOrder(g,'carrier')
  assert.equal(yardView(g).progress,0)
})

test('a full carrier consumes exactly 4 ferrite, 2 copper and 1 silica, with no ore from supplies',()=>{
  const g=universe()
  g.location=4
  const s=g.stars[4]
  s.stock=24
  startProject(g,1)
  shift(g,10)
  assert.equal(s.stock,24)
  assert.equal(yardView(g).progress,0)
  load(g,{ferrite:4,copper:2})
  assert.equal(shortage(g),'silica')
  shift(g)
  const y=inventory(g)
  assert.ok(y.plate>0)
  assert.equal(y.frame,0)
  const first=copy(y)
  assert.equal(advanceYards(g),'')
  assert.deepEqual(y,first)
  shift(g,12)
  assert.deepEqual(y.job.fitted,{frame:3,motor:2,controller:0,gas:0,jewel:0})
  assert.match(yardView(g).stage,/Needs silica/)
  assert.equal(y.coil,2)
  assert.equal(receiveFreight(g,1,'silica'),1)
  assert.equal(shortage(g),'')
  shift(g,5)
  assert.equal(g.ships.length,1)
  for(const k of ['ferrite','copper','silica','plate','coil','wafer','frame','motor','controller'])
    assert.equal(y[k],0,k)
})

test('a warship uses the same inventory after reload and preserves the carrier',()=>{
  const g=universe()
  carrier(g)
  const ship=copy(g.ships[0])
  load(g,{ferrite:7,copper:4,silica:2})
  startProject(g,2)
  assert.equal(yardView(g).level,2)
  assert.equal(yardView(g).capacity,48)
  shift(g,3)
  const next=copy(g)
  shift(g,7);shift(next,7)
  assert.deepEqual(next,g)
  assert.deepEqual(g.ships[0],ship)
  assert.equal(g.ships.length,2)
  assert.equal(g.ships[1].level,2)
  assert.notEqual(g.ships[1].id,ship.id)
})

test('cancellation releases fitted stock, preserves saved crew shifts and respects ownership',()=>{
  const g=universe()
  yardOrder(g,'liner')
  load(g,{frame:4,motor:3,controller:3})
  assert.equal(advanceYards(g),'')
  supplyYard(g,'rescue')
  shift(g)
  const y=inventory(g)
  assert.equal(y.crew,0)
  assert.equal(y.job.fitted.frame,4)
  yardOrder(g,'cancel')
  assert.deepEqual([y.frame,y.motor,y.controller],[4,3,3])
  assert.equal(y.job,null)
  yardOrder(g,'liner')
  g.location=4
  g.faction=1
  shift(g,6)
  assert.equal(g.ships.length,1)
  assert.equal(g.ships[0].capacity,96)
  assert.equal(g.ships[0].owner,0)
  assert.equal(g.ships[0].color,g.empires[0].color)
  assert.ok(g.log.some(r=>r.star===0 && r.text.includes('launched')))
})

test('gas and jewels enter successively and blocked launches consume nothing twice',()=>{
  const g=universe()
  g.ships=[{level:1},{level:2}]
  yardOrder(g,'tier-3')
  load(g,{frame:6,motor:5,controller:5})
  assert.equal(shortage(g),'gas')
  load(g,{gas:1})
  const deny=(s,level)=>s!==g.stars[0] || level!==3
  shift(g,12,deny)
  assert.equal(g.ships.length,2)
  assert.equal(yardView(g).progress,1)
  assert.equal(finishYard(g,g.stars[0],deny),'')
  assert.match(finishYard(g),/Citadel .* launched/)
  assert.equal(finishYard(g),'')
  startProject(g,4)
  load(g,{frame:7,motor:6,controller:6,gas:2})
  assert.equal(shortage(g),'jewel')
  shift(g,12)
  assert.equal(g.ships.length,3)
  assert.match(supplyYard(g,'ore',1,'jewel'),/Ark .* launched/)
  assert.equal(inventory(g).jewel,0)
})

test('module purchases consume loose components first, preserve spare wafers and fail atomically',()=>{
  const g=universe(), s=g.stars[0]
  load(g,{ferrite:1,copper:1})
  const before=copy(g)
  assert.match(craft(g,s,{motor:1,controller:1}),/silica/)
  assert.deepEqual(g,before)
  load(g,{silica:1,motor:1})
  assert.equal(craft(g,s,{motor:1,controller:1},false),'')
  assert.equal(s.yard.motor,1)
  assert.equal(craft(g,s,{motor:1,controller:1}),'')
  const y=s.yard
  assert.deepEqual([y.ferrite,y.copper,y.silica,y.motor,y.coil,y.wafer],[1,0,0,0,1,1])
  assert.equal(craft(g,s,{controller:1}),'')
  assert.equal(y.coil+y.wafer,0)
  assert.equal(y.job,null)
})

test('bins reject invalid loads and never seed Prospect stock in another sector',()=>{
  const g=universe()
  for(const n of [NaN,-2,0,1.5,Infinity,'1']) assert.equal(receiveFreight(g,n),0)
  assert.equal(receiveFreight(g,1,'job'),0)
  assert.equal(receiveFreight(g,100),24)
  assert.equal(receiveFreight(g,1),0)
  const state=copy(g.stars[0].yard)
  enter(g,'4')
  startProject(g,1)
  assert.equal(yardView(g).progress,0)
  assert.equal(receiveFreight(g,100),24)
  shift(g)
  enter(g,'')
  assert.deepEqual(g.stars[0].yard,state)
})

test('legacy ore, sections and paid fitting progress migrate once',()=>{
  const g=universe(),s=g.stars[0]
  s.yard={ore:4,plates:2,sections:1,job:{kind:'liner',owner:0,last:1,fitted:2},crew:2}
  const old=copy(g)
  yardView(g)
  assert.deepEqual(g,old)
  const y=inventory(g)
  assert.deepEqual([y.ferrite,y.plate,y.frame,y.crew],[4,2,3,2])
  assert.equal(inventory(g),y)
  assert.deepEqual(inventory(copy(g)),y)
  shift(g,3)
  assert.equal(y.job.fitted.frame,4)
  assert.equal(shortage(g),'copper')
})

test('a workshop stops before consuming materials on a full bin or a missing input',()=>{
  const g=universe(),s=g.stars[0]
  load(g,{copper:1})
  assert.match(producePart(g,s,'motor'),/ferrite/)
  assert.equal(s.yard.copper,1)
  load(g,{ferrite:1,silica:1})
  assert.equal(producePart(g,s,'motor'),'')
  assert.equal(producePart(g,s,'controller'),'')
  const y=s.yard
  assert.deepEqual([y.motor,y.controller,y.plate,y.coil,y.wafer],[1,1,1,0,1])
  load(g,{frame:24,plate:1})
  const before=copy(y)
  assert.match(producePart(g,s,'frame'),/full/)
  assert.ok(producePart(g,s,'ferrite'))
  assert.deepEqual(y,before)
})
