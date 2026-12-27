import test from 'node:test'
import assert from 'node:assert/strict'
import { passage, sailing, reserve, dockable, raider, repel } from './passage.mjs'
import { enter, universe, destination, scale } from './scales.mjs'
import { belt, carry } from './belts.mjs'
import { deed } from './society.mjs'
import { plot } from './chart.mjs'

const tug=()=>({x:192,y:0,tow:null,credits:42,fit:'shield',hull:86})
function trip(g,p,fire=false){
  let shots=0,lost=0
  for(let f=0;f<2600;f++){
    const v=g.voyage
    const step=passage(g,p,{action:fire||v.phase==='waiting',turn:v.raiders[0]?.side})
    if(step==='drop'){
      if(v.level>1) enter(g,v.port.address)
      deed(g,'visit',v.level===1?v.to:0)
      shots=v.raiders.length
    }
    if(step==='release'){
      lost=v.lost
      g.voyage=null
      return {shots,lost}
    }
  }
  assert.fail('No arrival')
}

test('berths follow the schedule even after a missed departure, cancelled passage or reload',()=>{
  const g=universe(), p=tug()
  const a=sailing(g,4,p)
  assert.ok(!reserve(g,1,p))
  assert.ok(!reserve(g,4,{...p,tow:'ore'}))
  assert.ok(reserve(g,4,p))
  assert.ok(reserve(g,null,p))
  assert.deepEqual(sailing(g,4,p),a)
  p.x=350
  assert.ok(!dockable(p))
  reserve(g,4,p)
  for(let f=0;f<a.depart;f++) passage(g,p,{action:true})
  assert.equal(g.voyage.phase,'waiting')
  assert.equal(g.voyage.depart,a.depart+1080)
  p.x=0
  passage(g,p,{action:true})
  assert.equal(g.voyage.phase,'aboard')
  assert.ok(!reserve(g,null,p))
  const copy=JSON.parse(JSON.stringify(g))
  assert.deepEqual(trip(g,p),{shots:0,lost:0})
  trip(copy,p)
  assert.deepEqual(copy,g)
  assert.equal(g.location,4)
})

test('arrivals are vulnerable until patrols close the window, broadsides save actual berths',()=>{
  const g=universe(), p=tug()
  reserve(g,6,p)
  const defend=structuredClone(g), patrolled=structuredClone(g)
  const failure=trip(g,p)
  assert.ok(failure.shots>=2 && failure.lost>0)
  assert.deepEqual(trip(defend,p,true),{shots:failure.shots,lost:0})
  Object.assign(patrolled.stars[6],{danger:0,patrol:1})
  assert.deepEqual(trip(patrolled,p),{shots:0,lost:0})
})

test('one step up carries an entire formation through a procedural sector and back',()=>{
  const g=universe(9), p=tug()
  const before=structuredClone(g.stars)
  g.belts[4]=belt(g,g.stars[4])
  const old=g.belts[4]
  assert.equal(scale(g,2).passengerName,'carriers')
  assert.equal(scale(g,3).passengerName,'warships')
  assert.ok(reserve(g,4,p,2))
  trip(g,p)
  assert.equal(g.address,'4')
  assert.notDeepEqual(g.stars,before)
  assert.equal(g.stars[0].name,scale(g,2).stars[4].name)
  assert.equal(g.belts[4],undefined)
  const next=belt(g,g.stars[0]).players[0]
  carry(p,next)
  assert.deepEqual([next.credits,next.fit,next.hull],[42,'shield',86])
  assert.ok(reserve(g,0,p,2))
  trip(g,p)
  assert.equal(g.address,'')
  assert.equal(g.belts[4],old)
  assert.equal(g.stars[4].name,before[4].name)
})

test('deep routes generate a single 32-node neighbourhood with reversible addresses',()=>{
  const g=universe(19)
  for (const level of [2,3,5,16,100,1000]){
    const chart=scale(g,level)
    assert.equal(chart.stars.length,32)
    assert.equal(new Set(chart.stars.map(s=>s.address)).size,32)
    assert.ok(plot(chart,3).length>1)
    const address=destination('',level,31)
    assert.equal(address.length,level-1)
    assert.equal(destination(address,level,0),'')
    assert.ok(reserve(g,4,tug(),level))
    trip(g,tug())
    assert.equal(scale(g,level).location,4)
    assert.ok(reserve(g,0,tug(),level))
    trip(g,tug())
  }
  assert.equal(Object.keys(g.archive).length,6)
})

test('a tug can interrupt a telegraphed raid with a sustained close cut',()=>{
  const g=universe(),p=tug()
  g.location=5
  g.fleets.push({from:6,to:5,owner:4,kind:'raid',ships:2,total:1,eta:1})
  const r=raider(g)
  assert.equal(repel(r,p,{action:true},175),false)
  p.x=r.x
  p.y=r.y
  for(let n=0;n<74;n++) assert.equal(repel(r,p,{action:true},175),false)
  assert.equal(repel(r,p,{action:true},175),true)
  deed(g,'defend',5,2)
  assert.equal(raider(g),undefined)
})
