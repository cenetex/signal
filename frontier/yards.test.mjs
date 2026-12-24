import test from 'node:test'
import assert from 'node:assert/strict'
import { universe, enter } from './scales.mjs'
import { pulse, deed } from './society.mjs'
import { yardView, yardOrder, supplyYard, advanceYards, receiveFreight } from './yards.mjs'

const copy=g=>JSON.parse(JSON.stringify(g))
const lots=y=>y.ore+y.plates/2+y.sections+(y.job?.fitted??0)
const watch=g=>{pulse(g);return advanceYards(g)}

test('a new Prospect pilot can launch a carrier in three watches',()=>{
  const g=universe(), before=copy(g)
  const menu=yardView(g)
  assert.equal(menu.level,undefined)
  assert.equal(menu.capacity,undefined)
  assert.match(yardOrder(g,'warship'),/carrier first/)
  yardOrder(g,'invalid')
  assert.deepEqual(g,before)
  yardOrder(g,'carrier')
  const s=g.stars[0], y=s.yard
  assert.equal(s.stock,10)
  assert.equal(y.ore,1)
  assert.equal(yardView(g).level,1)
  assert.equal(yardView(g).capacity,48)
  assert.equal(advanceYards(g),'')
  watch(g)
  assert.deepEqual([s.stock,y.ore,y.plates,y.sections],[9,0,4,0])
  assert.equal(yardView(g).progress,1/3)
  assert.equal(advanceYards(g),'')
  assert.equal(y.plates,4)
  watch(g)
  assert.deepEqual([y.plates,y.sections],[0,2])
  assert.equal(yardView(g).progress,2/3)
  assert.match(watch(g),/launched/)
  assert.equal(lots(y),0)
  assert.equal(g.ships.length,1)
  assert.deepEqual([g.ships[0].level,g.ships[0].capacity],[1,48])
  assert.equal(yardView(g).stage,'Ready')
  watch(g)
  assert.equal(g.ships.length,1)
})

test('no free raw material when the port cannot afford ore',()=>{
  const g=universe()
  const s=g.stars[4]
  g.location=4
  s.stock=1
  assert.match(yardOrder(g,'carrier'),/Need 2/)
  assert.equal(s.yard,undefined)
  s.stock=2
  yardOrder(g,'carrier')
  // Isolate the yard clock from the port's underlying production.
  for(let i=0;i<10;i++){
    g.turn++
    advanceYards(g)
  }
  assert.equal(s.stock,0)
  assert.match(yardView(g).stage,/Awaiting ore/)
  assert.equal(yardView(g).progress,0)
  assert.equal(lots(s.yard),0)
  assert.equal(receiveFreight(g,2),2)
  assert.equal(yardView(g).progress,0)
  for(let i=0;i<4;i++){
    g.turn++
    advanceYards(g)
  }
  assert.equal(lots(s.yard),0)
  assert.equal(g.ships.length,1)
})

test('flown ore reaches the furnace immediately, builders and rescuers add shifts',()=>{
  const g=universe()
  yardOrder(g,'carrier')
  const y=g.stars[0].yard
  for(const kind of ['ore','rescue','build']){
    deed(g,kind)
    supplyYard(g,kind)
    if(kind==='ore') assert.deepEqual([y.ore,y.plates],[1,2])
    if(kind==='rescue') assert.equal(y.crew,1)
  }
  assert.deepEqual([y.ore,y.plates,y.sections],[0,2,1])
  assert.match(watch(g),/launched/)
  assert.equal(y.crew,0)
  assert.equal(lots(y),0)
  assert.equal(g.ships.length,1)
})

test('a warship takes eight lots and keeps its carrier after a reload',()=>{
  const g=universe()
  yardOrder(g,'carrier')
  for(let i=0;i<3;i++) watch(g)
  const ship=copy(g.ships[0])
  assert.equal(receiveFreight(g,8),8)
  yardOrder(g,'warship')
  assert.equal(yardView(g).level,2)
  assert.equal(yardView(g).capacity,48)
  watch(g)
  watch(g)
  const next=copy(g)
  for(let i=0;i<8;i++){
    watch(g)
    watch(next)
  }
  assert.deepEqual(next,g)
  assert.equal(lots(g.stars[0].yard),0)
  assert.deepEqual(g.ships[0],ship)
  assert.equal(g.ships.length,2)
  assert.equal(g.ships[1].level,2)
  assert.notEqual(g.ships[1].id,ship.id)
})

test('a stopped liner keeps its material, charges its deposit and can fund smaller builds',()=>{
  const g=universe()
  receiveFreight(g,3)
  yardOrder(g,'liner')
  const s=g.stars[0]
  for(let i=0;i<3;i++){
    g.turn++
    advanceYards(g)
    assert.equal(lots(s.yard),4)
  }
  assert.ok(s.yard.job.fitted>0)
  yardOrder(g,'cancel')
  assert.equal(s.stock,8)
  assert.equal(lots(s.yard),4)
  assert.equal(s.yard.job,null)
  for(const count of [1,2]){
    yardOrder(g,'carrier')
    assert.equal(yardView(g).progress,2/3)
    g.turn++
    advanceYards(g)
    assert.equal(g.ships.length,count)
    assert.equal(lots(s.yard),4-2*count)
  }
})

test('bulk freight is bounded, never grants Prospect ore in another sector',()=>{
  const g=universe()
  for(const units of [NaN,-2,0,1.5,Infinity,'1']) assert.equal(receiveFreight(g,units),0)
  assert.equal(receiveFreight(g,100),23)
  assert.equal(receiveFreight(g,1),0)
  yardOrder(g,'liner')
  watch(g)
  const state=copy(g.stars[0].yard)
  enter(g,'4')
  assert.equal(receiveFreight(g,100),24)
  watch(g)
  enter(g,'')
  assert.deepEqual(g.stars[0].yard,state)
})

test('a remote yard finishes for its commissioning flag while the pilot visits another port',()=>{
  const g=universe()
  receiveFreight(g,3)
  yardOrder(g,'liner')
  g.location=4
  g.faction=1
  for(let i=0;i<5;i++) assert.equal(watch(g),'')
  assert.equal(g.ships.length,1)
  assert.equal(g.ships[0].capacity,96)
  assert.equal(g.ships[0].owner,0)
  assert.equal(g.ships[0].color,g.empires[0].color)
  assert.ok(g.log.some(r=>r.star===0 && r.text.includes('launched')))
})
