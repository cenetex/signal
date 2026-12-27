import { active, dock, latch, projectView } from './descent.mjs'
import { collect, industry, resolveWork, deliver } from './economy.mjs'
import { setTraffic, flyField } from './range.mjs'
import test from 'node:test'
import assert from 'node:assert/strict'
import { universe } from './scales.mjs'
import { deed, pulse } from './society.mjs'
import { WATCH } from './passage.mjs'
import { notebook, exchange } from './intel.mjs'
import { startProject, deposit, advanceYards, yardView } from './yards.mjs'
import { assign, lanes, stepRoutes, convoy, protect, miss } from './convoys.mjs'

function captain(){
  const g=universe()
  g.ships=[{id:'licence',level:1}]
  return g
}
function tick(g){
  g.clock+=WATCH
  pulse(g)
  return industry(g)
}

test('only a flown lane with local crew can start a freight line',()=>{
  const g=universe()
  assert.match(assign(g,4),/carrier/)
  g.ships=[{level:1}]
  notebook(g,1)
  exchange(g,{credits:10},1,'buy',4)
  assert.match(assign(g,4),/survey/)
  assert.match(assign(g,26),/direct/)
  assert.deepEqual(g.routes,[])
  deed(g,'visit',4)
  const source=g.stars[4]
  const ships=source.ships
  source.ships=0
  assert.match(assign(g,0),/crew/)
  source.ships=ships
  source.stock=1
  g.clock=1000
  assert.match(assign(g,0),/1 silica due/)
  assert.equal(source.stock,1)
  assert.equal(source.mine.silica,1)
  const trip=convoy(g)
  assert.equal(trip.captain,source.captain)
  assert.equal(trip.from,source.name)
  assert.equal(trip.to,'Prospect')
  assert.equal(trip.progress,0)
  g.clock+=700
  assert.equal(convoy(g).progress,.5)
  assert.equal(miss(g,trip.id),'')
  assert.ok(protect(g,trip.id))
  assert.equal(protect(g,trip.id),'')
  assert.equal(convoy(g).protected,true)
  deed(g,'visit',0)
  assert.equal(lanes(g).find(row=>row.to===4).route.captain,source.captain)
  assert.match(assign(g,4),/stop/)
  assert.match(assign(g,4),/Final shipment/)
  assert.equal(g.stars[0].yard,undefined)
  tick(g)
  assert.equal(g.stars[0].yard.silica,1)
  assert.equal(g.routes[0].proceeds,2)
  assert.equal(g.routes[0].delivered,1)
  assert.equal(convoy(g),null)
  assert.equal(stepRoutes(g),'')
  assert.equal(g.stars[0].yard.silica,1)
})

test('protecting Kitewell interrupts the actual Lantern raid and denies tribute',()=>{
  const g=captain()
  deed(g,'visit',5)
  assign(g,0)
  tick(g)
  tick(g)
  const trip=convoy(g)
  assert.ok(trip.threat)
  assert.ok(g.fleets.some(f=>f.from===6 && f.to===5 && f.kind==='raid'))
  assert.match(g.routes[0].status,/Raid from Lantern/)
  const saved=JSON.parse(JSON.stringify(g))
  const missed=JSON.parse(JSON.stringify(g))
  assert.ok(protect(saved,trip.id))
  assert.equal(saved.fleets.some(f=>f.from===6 && f.to===5),false)
  assert.ok(miss(missed,trip.id))
  assert.equal(protect(missed,trip.id),'')
  assert.equal(missed.routes[0].lost,0)
  tick(g)
  tick(missed)
  tick(saved)
  for(const world of [missed,g]){
    assert.equal(world.stars[5].cores,0)
    assert.equal(world.dragon.hoard,1)
    assert.equal(world.routes[0].lost,1)
    assert.equal(world.routes[0].delivered,2)
    assert.equal(protect(world,trip.id),'')
  }
  assert.equal(saved.stars[5].cores,1)
  assert.equal(saved.dragon.hoard,0)
  assert.equal(saved.routes[0].lost,0)
  assert.equal(saved.routes[0].delivered,3)
  assert.equal(saved.stars[0].yard.copper,g.stars[0].yard.copper+1)
})

test('captains keep working out of view without paying twice or overfilling bins',()=>{
  const g=captain()
  deed(g,'visit',4)
  assign(g,0)
  deed(g,'visit',5)
  assert.equal(convoy(g),null)
  for(let i=0;i<60;i++){
    tick(g)
    assert.equal(stepRoutes(g),'')
  }
  const r=g.routes[0]
  assert.ok(r.delivered>=6)
  assert.equal(r.proceeds,12)
  assert.ok(g.stars[0].stock<=24)
  assert.ok(g.stars[0].yard.silica<=24)
  assert.equal(g.empires[0].trust,0)
  assert.ok(yardView(g).lines[0].startsWith('0 ferrite'))
})

test('a captain runs one lane; threatened trips take priority at shared ports',()=>{
  const g=captain()
  deed(g,'visit',4)
  assign(g,0)
  deed(g,'visit',5)
  assign(g,0)
  deed(g,'visit',0)
  tick(g)
  tick(g)
  const c=convoy(g)
  assert.equal(c.from,g.stars[5].name)
  assert.ok(c.threat)
  assert.ok(protect(g,c.id))
  assert.equal(convoy(g).from,g.stars[4].name)
  deed(g,'visit',5)
  const target=g.stars[5].links.find(i=>i!==0)
  g.stars[target].visited=true
  g.stars[target].pop=1
  assert.match(assign(g,target),/already runs/)
})

test('one escort pays once, lands real ore and supplies a Citadel project',()=>{
  const g=universe(), p={credits:0}
  deed(g,'visit',5)
  deed(g,'visit',0)
  for(const level of [1,2]){
    if(level===1) deliver(g,'ore')
    else {
      startProject(g,2)
      for(const [key,n] of Object.entries({frame:5,motor:4,controller:4})) deposit(g,g.stars[0],key,n)
      for(let i=0;i<6;i++){pulse(g); advanceYards(g)}
    }
    const {x,y}=dock(g)
    Object.assign(active(g)?.ship??p,{x,y})
    assert.ok(latch(g,p))
  }
  startProject(g,3)
  assert.match(assign(g,5),/ferrite due/)
  const f=active(g)
  let work
  for(let i=0;i<90 && !work;i++){
    setTraffic(f,convoy(g),g.stars[0])
    const {x,y}=f.convoy.pilot
    Object.assign(f.ship,{x,y,vx:0,vy:0})
    work=flyField(f,{action:true})
    g.clock++
  }
  assert.equal(work.protectedId,convoy(g).id)
  assert.match(resolveWork(g,p,work),/18 CR/)
  assert.equal(resolveWork(g,p,work),'')
  assert.equal(p.credits,18)
  assert.equal(g.construction.duty,true)
  assert.ok(projectView(g).requires)
  g.clock=WATCH
  pulse(g)
  industry(g)
  assert.equal(g.stars[5].yard.ferrite,1)
  assert.match(projectView(g).requires,/Carrier/)
  assert.equal(collect(g,p),'Freight +2 CR')
  assert.equal(collect(g,p),'')
  assert.equal(p.credits,20)
})
