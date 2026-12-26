import { test } from 'node:test'
import assert from 'node:assert/strict'
import { universe } from './scales.mjs'
import { automate, deliver, industry } from './economy.mjs'
import { available, depot, extract, payable, withdraw } from './materials.mjs'
import { deposit } from './yards.mjs'
import { stationPlan, count } from './station.mjs'
import { encodeRealm, decodeRealm } from './storage.mjs'

function setup(){
  const g=universe()
  deliver(g,'ore')
  const s=g.stars[0]
  return {g,s,mine:depot(s),y:s.yard}
}

test('legacy stations have one working district each, expansion stays local',()=>{
  const {g,s,mine}=setup()
  for(const k of ['hub','drill','workshop','slipway']) assert.equal(count(s,k),1)
  s.station=[...stationPlan(s),{kind:'drill',x:2,y:0}]
  assert.equal(count(g.stars[4],'drill'),1)
  const before={...mine}
  g.turn=3
  extract(g,s)
  extract(g,s)
  assert.deepEqual(mine,{...before,ferrite:before.ferrite+2})
  const copy=decodeRealm(encodeRealm(g))
  assert.deepEqual(stationPlan(copy.stars[0]),s.station)
  mine.ferrite=11
  g.turn++
  extract(g,s)
  assert.equal(mine.ferrite,12)
})

test('workshops each transfer one real lot and cannot replay a watch',()=>{
  const {g,s,mine,y}=setup()
  s.station=[...stationPlan(s),{kind:'workshop',x:1,y:1}]
  automate(g,'mine')
  Object.assign(mine,{ferrite:1,copper:1,silica:2})
  s.minedAt=g.turn
  industry(g)
  assert.equal(y.ferrite+y.copper+y.silica,2)
  assert.equal(mine.ferrite+mine.copper+mine.silica,2)
  const copy=decodeRealm(encodeRealm(g))
  industry(copy)
  assert.deepEqual(copy.stars[0].mine,mine)
  assert.deepEqual(copy.stars[0].yard,y)
})

test('parallel workshops consume stock once and stop when a component bin fills',()=>{
  const {g,s,mine,y}=setup()
  s.station=[...stationPlan(s),{kind:'workshop',x:1,y:1},{kind:'workshop',x:1,y:-1}]
  automate(g,'mine')
  automate(g,'frame')
  mine.ferrite=5
  deposit(g,s,'frame',22)
  s.minedAt=g.turn
  industry(g)
  assert.equal(y.frame,24)
  assert.equal(mine.ferrite,3)
  assert.equal(y.ferrite,0)
  assert.match(s.blocked,/full/)
  assert.equal(payable(s,'frame',24),2)
  assert.equal(withdraw(s,'frame',2),true)
  assert.equal(payable(s,'frame',22),0)
  automate(g,'off')
  s.minedAt=++g.turn
  industry(g)
  assert.equal(available(s,'frame'),22)
  assert.equal(mine.ferrite,3)
})
