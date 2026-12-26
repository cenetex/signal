import { test } from 'node:test'
import assert from 'node:assert/strict'
import { universe, WATCH } from './scales.mjs'
import { deed, pulse } from './society.mjs'
import { craft, deposit, startProject } from './yards.mjs'
import { available, extract, withdraw } from './materials.mjs'
import { automate, collect, deliver, industry, pickup, resolveWork } from './economy.mjs'
import { assign, stepRoutes } from './convoys.mjs'
import { active, latch } from './descent.mjs'
import { commitLayout } from './modules.mjs'
import { encodeRealm, decodeRealm } from './storage.mjs'

function prospect(){
  const g=universe()
  deliver(g,'ore')
  return g
}
function watch(g){
  g.clock+=WATCH
  pulse(g)
  industry(g)
}

test('one shuttle can feed an entire warship at Prospect with no free assembly',()=>{
  const g=prospect(),s=g.stars[0]
  for(const key of ['frame','motor','controller']) deposit(g,s,key)
  assert.match(automate(g,'install'),/online/)
  assert.equal(s.yard.frame+s.yard.motor+s.yard.controller,0)
  startProject(g,2)
  for(let i=0;i<30 && g.ships.length===1;i++){
    watch(g)
    const copy=encodeRealm(g)
    industry(g)
    assert.equal(encodeRealm(g),copy)
  }
  assert.equal(g.ships.length,2)
  assert.equal(g.ships[1].level,2)
  assert.ok(!s.yard.job)
})

test('a specialist line fabricates actual exports and never pays for a round trip twice',()=>{
  const g=prospect(),s=g.stars[0],p={credits:0}
  for(const key of ['frame','motor','controller']) deposit(g,s,key)
  automate(g,'install')
  automate(g,'motor')
  watch(g)
  watch(g)
  assert.equal(s.yard.motor,1)
  automate(g,'off')
  deed(g,'visit',4)
  deed(g,'visit',0)
  assign(g,4,'motor')
  assign(g,4)
  assert.equal(s.yard.motor,0)
  watch(g)
  assert.equal(g.stars[4].yard.motor,1)
  collect(g,p)
  assert.equal(p.credits,2)
  deed(g,'visit',4)
  assign(g,0,'motor')
  watch(g)
  collect(g,p)
  assert.equal(s.yard.motor,1)
  assert.equal(p.credits,2)
})

test('stock at a full dock is queued even when returned from a full destination',()=>{
  const g=prospect(),s=g.stars[0]
  deed(g,'visit',4)
  deed(g,'visit',0)
  deposit(g,s,'ferrite',24)
  assign(g,4,'ferrite')
  assign(g,4)
  deposit(g,g.stars[4],'ferrite',24)
  g.turn++
  stepRoutes(g)
  assert.equal(s.overflow.ferrite,1)
  assert.equal(withdraw(s,'ferrite',available(s,'ferrite')+1),false)
  assert.equal(craft(g,s,{frame:1}),'')
  industry(g)
  assert.equal(s.yard.ferrite,24)
  assert.equal(s.overflow.ferrite,undefined)
  assert.equal(g.routes[0].delivered,0)
})

test('pilot and captain cannot use the same lot, and preferred pickups survive reload',()=>{
  const g=prospect(),s=g.stars[0]
  deed(g,'visit',5)
  deed(g,'visit',0)
  automate(g,'copper')
  assert.equal(pickup(g),'copper')
  assert.equal(pickup(decodeRealm(encodeRealm(g))),'copper')
  assign(g,5,'copper')
  assert.equal(available(s,'copper'),0)
  assert.equal(withdraw(s,'copper',1),false)
  assert.notEqual(pickup(g),'copper')
  assert.equal(g.routes[0].mineral,'copper')
})

test('gas skimmers and jewel extraction unlock in sequence, with eight watches per jewel',()=>{
  const g=prospect(),s=g.stars[4],b=g.stars[5]
  deed(g,'visit',4)
  deed(g,'visit',5)
  for(let i=1;i<=8;i++){g.turn=i;extract(g,s);extract(g,b)}
  assert.equal(b.mine.gas+s.mine.jewel,0)
  g.ships.push({level:2})
  for(let i=9;i<=16;i++){g.turn=i;extract(g,s);extract(g,b)}
  assert.ok(b.mine.gas)
  assert.equal(s.mine.jewel,0)
  g.ships.push({level:3})
  for(let i=17;i<=24;i++){g.turn=i;extract(g,s);extract(g,s)}
  assert.equal(s.mine.jewel,1)
})

test('mobile refining creates real coils, fitting spends them and cannot repeat',()=>{
  const g=prospect(),p={credits:0,x:192,y:0},s=g.stars[0]
  latch(g,p)
  resolveWork(g,p,{ore:1,mineral:'copper',refined:true})
  assert.equal(s.yard.coil,2)
  assert.equal(s.yard.copper,0)
  deposit(g,s,'ferrite')
  const layout=[...active(g).ship.layout,{kind:'refinery',x:0,y:-1}]
  assert.match(commitLayout(g,layout,'station'),/rebuilt/)
  assert.match(commitLayout(g,[...layout,{kind:'refinery',x:1,y:-1},{kind:'drive',x:2,y:0}],'station'),/Need/)
  assert.deepEqual(s.station,active(g).ship.layout)
  assert.equal(s.yard.plate,1)
  assert.equal(s.yard.coil,1)
  const copy=decodeRealm(encodeRealm(g))
  assert.equal(active(copy).ship.modules.at(-1),'refinery')
  assert.equal(copy.ships[0].modules.at(-1),'refinery')
})

test('starter shuttle spends the mine stock only once and delivers the offcuts',()=>{
  const g=prospect(),s=g.stars[0]
  assert.match(automate(g,'mine'),/online/)
  assert.equal(s.mine.ferrite+s.mine.copper+s.mine.silica,0)
  assert.equal(s.yard.plate,1)
  assert.equal(s.yard.wafer,1)
  const before=encodeRealm(g)
  assert.match(automate(g,'mine'),/No shuttle/)
  assert.equal(encodeRealm(g),before)
  startProject(g,2)
  for(let i=0;i<24 && g.ships.length===1;i++) watch(g)
  assert.equal(g.ships[1].level,2)
})
