import test from 'node:test'
import assert from 'node:assert/strict'
import { blueprint, assess, commitLayout } from './modules.mjs'
import { universe } from './scales.mjs'
import { inventory, yardOrder, yardView, advanceYards, supplyYard } from './yards.mjs'
import { registerFleet, latch, undock, dock } from './descent.mjs'
import { stationPlan } from './station.mjs'
import { makeField, bindDepot, setTraffic, flyField, fieldGuide } from './range.mjs'

function setup(level=1){
  const hull={id:'a',level,capacity:48,name:'Oriel',layout:blueprint({})}
  const field=makeField(7,hull)
  const yard={frame:2,motor:2,controller:1,gas:1,jewel:1}
  const g={stars:[{pop:2,yard}],location:0,ships:[hull],helms:[field]}
  return {field,hull,yard:inventory(g),g}
}

const add=(g,kind,x=0,y=1)=>commitLayout(g,[...g.ships[0].layout,{x,y,kind}])

test('rebuilding is atomic, including moving parts and one-time salvage',()=>{
  const {field:f,hull,yard,g}=setup()
  const before=structuredClone(g)
  const start=blueprint(hull)
  const layout=[...start,{x:0,y:1,kind:'cargo'}]
  assert.deepEqual(assess(g,layout).cost,{frame:1})
  assert.deepEqual(g,before)
  f.ship.x=1600
  assert.equal(commitLayout(g,layout),'Return to exchange')
  f.ship.x=0
  f.cargo=1
  assert.equal(commitLayout(g,layout),'Unload first')
  f.cargo=0
  g.voyage={}
  assert.match(commitLayout(g,layout),/passage/)
  delete g.voyage
  assert.deepEqual(g,before)
  assert.match(commitLayout(g,layout),/Rebuilt/)
  layout.at(-1).y=-1
  assert.equal(hull.layout.at(-1).y,1)
  assert.match(commitLayout(g,layout),/Rebuilt/)
  assert.equal(yard.frame,1)
  assert.deepEqual(f.ship.layout,hull.layout)
  commitLayout(g,start)
  commitLayout(g,start)
  assert.equal(yard.plate,1)
  assert.equal(yard.frame,1)
})

test('only the attached depot can load a freighter, then unloading transfers once',()=>{
  for(const kind of ['cargo','refinery']){
    const {field:f,g}=setup()
    add(g,kind)
    const meet=(field,n)=>{
      const {x,y}=field.ports[n]
      Object.assign(field.ship,{x,y})
      return flyField(field,{action:true})
    }
    assert.equal(meet(f,1),null)
    assert.equal(fieldGuide(f).title,'Waiting for miners')
    const stock={ferrite:2,copper:3}
    bindDepot(f,stock,'copper')
    assert.match(meet(f,1).text,/copper/)
    assert.equal(f.cargo,kind==='cargo'?3:2)
    assert.equal(stock.copper,3-f.cargo)
    assert.equal(stock.ferrite,2)
    const saved=JSON.parse(JSON.stringify(f))
    assert.equal(saved.stock,undefined)
    const receipt=meet(saved,0)
    assert.equal(receipt.refined,kind==='refinery')
    assert.equal(receipt.mineral,'copper')
    assert.equal(receipt.ore+stock.copper,3)
    assert.equal(meet(saved,0),null)
  }
})

test('battery can intercept at longer range with the correct manifest',()=>{
  const {g,field:f}=setup(2)
  setTraffic(f,{id:'1',captain:'Osprey',from:'Sol',to:'Prospect',mineral:'controller',cargo:1,threat:true,progress:.4})
  const a=f.convoy.attacker
  assert.match(add(g,'battery'),/Rebuilt/)
  Object.assign(f.ship,{x:a.x+375,y:a.y})
  assert.equal(fieldGuide(f).verb,'Fire')
  for(let i=0;i<17;i++) assert.equal(flyField(f,{action:true}),null)
  const event=flyField(f,{action:true})
  assert.equal(event.protectedId,'1')
  assert.match(event.text,/controller/)
})

test('advanced drive costs gas and jewel, changes acceleration and turning',()=>{
  const {field:f,g,yard}=setup(), plain=setup().field
  const poor=setup()
  poor.yard.jewel=0
  assert.match(add(poor.g,'drive+'),/jewel/)
  assert.equal(poor.yard.gas,1)
  assert.equal(poor.yard.motor,2)
  assert.match(add(g,'drive+'),/Rebuilt/)
  assert.equal(yard.gas+yard.jewel,0)
  for(const field of [plain,f]) flyField(field,{thrust:1,turn:1})
  assert.ok(f.ship.vx>plain.ship.vx && f.ship.angle>plain.ship.angle)
})

test('extra cargo stacks while specialist machines are unique',()=>{
  const {field:f,g,hull,yard}=setup()
  assert.match(add(g,'refinery'),/Rebuilt/)
  assert.match(add(g,'refinery',0,-1),/One Smelter/)
  assert.equal(yard.motor,1)
  assert.match(add(g,'cargo',1,1),/Rebuilt/)
  assert.match(add(g,'cargo',1,-1),/Rebuilt/)
  bindDepot(f,{silica:7})
  Object.assign(f.ship,{x:f.ports[1].x,y:f.ports[1].y})
  flyField(f,{action:true})
  assert.equal(f.cargo,6)
  assert.equal(f.refined,true)
  assert.equal(f.stock.silica,1)
  assert.deepEqual(f.ship.modules,hull.modules)
})

test('legacy bays become movable pieces once, preserving capacity and passengers',()=>{
  const {g,hull,field}=setup()
  delete hull.layout
  hull.modules=['frame','drive','bridge','hangar',null,'cargo','hangar+']
  hull.capacity=96
  field.ship.loaded=17
  registerFleet(g)
  const copy=structuredClone(g)
  registerFleet(g)
  assert.deepEqual(g,copy)
  assert.equal(field.ship.layout.filter(c=>c.kind==='hangar').length,2)
  assert.deepEqual(field.ship.layout,hull.layout)
  assert.equal(field.ship.loaded,17)
  assert.match(add(g,'hangar',1,1),/Rebuilt/)
  assert.equal(field.ship.capacity,144)
  assert.equal(field.ship.loaded,17)
})

test('detached, overlapping, missing, invalid and off-grid parts cannot consume stock',()=>{
  const {g,hull}=setup()
  const before=structuredClone(g)
  for(const cell of [{x:2,y:1},{x:0,y:0},{x:4,y:0},{x:1.5,y:0},{x:0,y:1,kind:'hub'},null]){
    const layout=[...hull.layout,cell&&{kind:'frame',...cell}]
    assert.doesNotMatch(commitLayout(g,layout),/Rebuilt/)
  }
  for(const kind of ['bridge','hangar','drive']){
    assert.doesNotMatch(commitLayout(g,hull.layout.filter(p=>p.kind!==kind)),/Rebuilt/)
  }
  assert.deepEqual(g,before)
})

test('drive count affects thrust while mass farther from the bridge reduces turn rate',()=>{
  const {g,hull}=setup()
  const base=blueprint(hull)
  const near=assess(g,[...base,{kind:'drive',x:0,y:1}])
  const far=assess(g,[...base,{kind:'drive',x:-3,y:0}])
  assert.ok(near.thrust>100)
  assert.equal(near.thrust,far.thrust)
  assert.ok(near.turn>far.turn)
})

test('a custom ship consumes its own bill, survives a saved order and redocks with the same shape',()=>{
  let g=universe()
  yardOrder(g,'carrier')
  supplyYard(g,'ore')
  const design=[...blueprint({}),{kind:'drive',x:-2,y:-1},{kind:'hangar',x:0,y:1}]
  const quote=assess(g,design,yardView(g).orders.find(o=>o.kind==='warship'))
  assert.deepEqual(quote.cost,{frame:6,motor:6,controller:5})
  assert.match(yardOrder(g,'warship',design),/ordered/)
  assert.deepEqual(yardView(g).capacity,96)
  Object.assign(inventory(g),quote.cost)
  g=JSON.parse(JSON.stringify(g))
  for(let i=0;i<15;i++){g.turn++;advanceYards(g)}
  assert.deepEqual(g.ships[1].layout,design)
  for(const key of Object.keys(quote.cost)) assert.equal(inventory(g)[key],0)
  const p=dock(g)
  assert.ok(latch(g,p))
  Object.assign(g.helms[0].ship,{x:dock(g).x,y:0})
  assert.ok(latch(g,p))
  assert.deepEqual(g.helms[1].ship.layout,design)
  assert.ok(undock(g,p))
  assert.deepEqual(dock(g).layout,design)
})

test('slipways consume parts once and speed up subsequent shifts',()=>{
  const g=universe(),s=g.stars[0],y=inventory(g)
  const layout=[...stationPlan(s),{x:0,y:-1,kind:'slipway'}]
  assert.match(commitLayout(g,layout,'station'),/Need/)
  assert.equal(s.station,undefined)
  Object.assign(y,{frame:2,motor:1})
  assert.match(commitLayout(g,layout,'station'),/rebuilt/)
  assert.equal(y.frame+y.motor,0)
  yardOrder(g,'liner')
  y.frame=4
  const single=structuredClone(g)
  delete single.stars[0].station
  for(const state of [g,single]){state.turn++;advanceYards(state)}
  assert.equal(y.job.fitted.frame,inventory(single).job.fitted.frame+1)
})
