import test from 'node:test'
import assert from 'node:assert/strict'
import { defaultModules, fittings, refit, utility, sockets } from './modules.mjs'
import { makeField, bindDepot, setTraffic, flyField, fieldGuide } from './range.mjs'

function setup(level=1){
  const hull={id:'a',level,capacity:48,name:'Oriel',modules:defaultModules(level)}
  const field=makeField(7,hull)
  const yard={frame:2,motor:2,controller:1,gas:1,jewel:1}
  const g={stars:[{pop:2,yard}],location:0,ships:[hull],helms:[field]}
  return {field,hull,yard,g}
}

test('one paid kit changes both the registry and helm without stacking',()=>{
  const {field:f,hull,yard,g}=setup()
  const before=structuredClone(g)
  assert.ok(fittings(g).some(o=>o.kind==='refinery' && !o.reason))
  assert.deepEqual(g,before)
  assert.match(refit(g,'cargo'),/installed/)
  assert.equal(utility(hull),'cargo')
  assert.equal(yard.frame,1)
  assert.equal(refit(g,'cargo'),'Installed')
  assert.equal(yard.frame,1)
  refit(g,'refinery')
  assert.deepEqual(hull.modules,[...defaultModules(1),'refinery'])
  assert.deepEqual(f.ship.modules,hull.modules)
  assert.equal(yard.motor,1)
  assert.equal(yard.frame,1)
  refit(g,'mining')
  assert.equal(yard.controller,0)
  f.ship.x=1600
  assert.equal(refit(g,'cargo'),'Return to exchange')
  f.ship.x=0
  f.cargo=1
  assert.equal(refit(g,'cargo'),'Unload first')
  g.voyage={}
  assert.deepEqual(fittings(g),[])
  assert.equal(yard.frame,1)
})

test('only the attached depot can load a freighter, then unloading transfers once',()=>{
  for(const kind of ['cargo','refinery']){
    const {field:f,g}=setup()
    refit(g,kind)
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
  assert.match(refit(g,'battery',undefined,2),/installed/)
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
  assert.match(refit(poor.g,'drive+'),/jewel/)
  assert.equal(poor.yard.gas,1)
  assert.equal(poor.yard.motor,2)
  assert.match(refit(g,'drive+'),/installed/)
  assert.equal(yard.gas+yard.jewel,0)
  for(const field of [plain,f]) flyField(field,{thrust:1,turn:1})
  assert.ok(f.ship.vx>plain.ship.vx && f.ship.angle>plain.ship.angle)
})

test('independent hardpoints preserve gaps, stack different kits and forbid duplicate fits',()=>{
  const {field:f,g,hull,yard}=setup()
  assert.deepEqual([1,2,3,4,1800].map(level=>sockets({level})),[2,3,4,4,4])
  assert.deepEqual(fittings(g,undefined,-1),[])
  assert.deepEqual(fittings(g,undefined,.5),[])
  assert.deepEqual(fittings(g,undefined,2),[])
  assert.match(refit(g,'refinery',undefined,1),/installed/)
  assert.deepEqual(hull.modules.slice(4),[null,'refinery'])
  assert.match(refit(g,'refinery'),/Already fitted/)
  assert.equal(yard.motor,1)
  assert.match(refit(g,'cargo'),/installed/)
  bindDepot(f,{silica:6})
  Object.assign(f.ship,{x:f.ports[1].x,y:f.ports[1].y})
  flyField(f,{action:true})
  assert.equal(f.cargo,4)
  assert.equal(f.refined,true)
  assert.equal(f.stock.silica,2)
  assert.deepEqual(f.ship.modules,hull.modules)
})

test('hangar extension survives reload, never compounds, and salvages only once',()=>{
  const {field:f,g,hull}=setup(3)
  f.ship.loaded=17
  assert.match(refit(g,'hangar+',undefined,3),/installed/)
  assert.deepEqual([f.ship.capacity,hull.capacity,f.ship.loaded],[96,96,34])
  const copy=JSON.parse(JSON.stringify(g))
  const ship=copy.helms[0].ship
  assert.match(refit(copy,'hangar+',undefined,1),/Already fitted/)
  assert.match(refit(copy,'drive+'),/installed/)
  assert.equal(ship.capacity,96)
  assert.equal(utility(ship,3),'hangar+')
  assert.match(refit(copy,'remove',undefined,3),/removed/)
  assert.deepEqual([ship.capacity,copy.ships[0].capacity,ship.loaded],[48,48,17])
  assert.equal(utility(ship),'drive+')
  assert.equal(utility(ship,3),null)
  assert.equal(refit(copy,'remove',undefined,3),'Fitting unavailable')
  assert.equal(copy.stars[0].yard.plate,1)
  assert.equal(copy.stars[0].yard.frame,0)
})
