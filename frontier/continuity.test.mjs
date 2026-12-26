import test from 'node:test'
import assert from 'node:assert/strict'
import { universe, enter, WATCH } from './scales.mjs'
import { deed, pulse } from './society.mjs'
import { yardOrder, advanceYards, receiveFreight } from './yards.mjs'
import { encodeRealm, decodeRealm } from './storage.mjs'
import { makeField, flyField } from './range.mjs'
import { belt } from './belts.mjs'

test('returning to a sector resolves each watch boundary, tribute and yard shifts once',()=>{
  const g=universe()
  g.routes.push({id:'outpost',trips:0})
  deed(g,'screen')
  yardOrder(g,'carrier')
  receiveFreight(g,1)
  g.clock=WATCH-1
  enter(g,'4')
  assert.deepEqual(g.routes,[])
  g.routes.push({id:'another'})
  for(let n=1;n<=9;n++){
    g.clock=n*WATCH
    pulse(g)
  }
  g.clock+=53
  const empires=structuredClone(g.empires)
  const times=[]
  const settle=s=>{
    times.push(s.clock)
    s.routes[0].trips++
    advanceYards(s)
  }
  enter(g,'',settle)
  assert.equal(g.clock,9*WATCH+53)
  assert.deepEqual(times,Array.from({length:9},(_,i)=>(i+1)*WATCH))
  assert.equal(g.turn,10)
  assert.equal(g.dragon.due,17)
  assert.ok(g.dragon.culled+g.dragon.hoard>0)
  assert.equal(g.stars[0].escort,0)
  assert.deepEqual(g.empires,empires)
  assert.equal(g.ships.length,1)
  assert.deepEqual(g.routes,[{id:'outpost',trips:9}])
  enter(g,'4',settle)
  assert.deepEqual(g.routes,[{id:'another'}])
  enter(g,'',settle)
  assert.equal(times.length,9)
  assert.equal(g.ships.length,1)
})

test('very old sectors have bounded replay with tribute and watch phase preserved',()=>{
  const g=universe()
  enter(g,'2')
  g.clock=100003*WATCH+12
  let count=0
  enter(g,'',()=>count++)
  assert.ok(count>56 && count<=64)
  assert.equal(g.turn,100004)
  assert.equal(g.dragon.due,100009)
  assert.equal(g.clock,100003*WATCH+12)
})

test('legacy archives have no invented elapsed time and retain tug damage',()=>{
  const g=universe()
  g.belts[1]=belt(g,g.stars[1])
  g.belts[1].rocks[0].hp=7
  enter(g,'3')
  delete g.archive[''].departed
  delete g.archive[''].routes
  delete g.routes
  g.clock+=12*WATCH
  const copy=decodeRealm(JSON.stringify(g))
  enter(copy,'',()=>assert.fail('no timestamp'))
  assert.equal(copy.turn,1)
  assert.equal(copy.belts[1].rocks[0].hp,7)
  assert.deepEqual(copy.routes,[])
  assert.equal(decodeRealm(null),null)
})

test('seed deltas preserve parked and active mission state across repeated saves',()=>{
  const g=universe()
  const fields=Array.from({length:15},(_,i)=>makeField(997+i,{level:i+1,capacity:48}))
  for(const f of fields) for(let i=0;i<5;i++) flyField(f,{thrust:1})
  fields[0].cargo=2
  fields[0].refined=true
  fields[0].ports[1].ready=900
  fields[1].rocks[3].hit=7
  fields[2].core='Caliri'
  fields[3].rocks[0].x+=21
  fields[4].traffic.pop()
  fields[7].convoy={id:'escort',pilot:{x:7,y:9},cargo:2}
  g.stars[0].hangars={1:fields[0],2:fields[1]}
  enter(g,'5')
  g.stars[0].hangars={3:fields[2],4:fields[3]}
  g.helms=fields.slice(4)
  const legacy=JSON.stringify(g)
  const compact=encodeRealm(g)
  assert.ok(compact.length<legacy.length*.70)
  assert.equal(JSON.stringify(g),legacy)
  const restored=decodeRealm(compact)
  assert.deepEqual(restored,JSON.parse(legacy))
  restored.helms[1].ports[0].ready=27
  assert.deepEqual(decodeRealm(encodeRealm(restored)),restored)
  enter(restored,'')
  restored.stars[0].hangars[1].cargo=0
  enter(restored,'5')
  assert.equal(decodeRealm(encodeRealm(restored)).archive[''].stars[0].hangars[1].cargo,0)
})
