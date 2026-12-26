import test from 'node:test'
import assert from 'node:assert/strict'
import { enter, scale, universe } from './scales.mjs'
import { galaxy } from './galaxy.mjs'
import { belt } from './belts.mjs'
import { target } from './sim.mjs'

test('new horizons leave existing routes and the first Prospect flight intact',()=>{
  const g=universe()
  const before=structuredClone(g.stars)
  assert.equal(before[4].name,'Tarn')
  const destinations=scale(g,2).stars
  assert.equal(Object.keys(g.archive).length,0)
  const industries=new Set()
  for(const next of destinations.slice(1)){
    enter(g,next.address)
    const hub=g.stars[0]
    industries.add(hub.specialty)
    for(const key of ['name','color','specialty','owner','patrol','danger','relic'])
      assert.equal(hub[key],next[key])
    const original=galaxy(g.seed)
    assert.deepEqual(g.stars.map(s=>s.links),original.map(s=>s.links))
    assert.equal(new Set(g.stars.map(s=>s.name)).size,32)
    assert.ok(g.stars.every(s=>s.specialty))
  }
  assert.equal(industries.size,4)
  enter(g,'')
  assert.deepEqual(g.stars,before)
})

test('charts keep unique names and clear sight lines across scale and cache eviction',()=>{
  const g=universe(301)
  enter(g,'4m6')
  const before=scale(g,2).stars
  for(let level=2;level<=20;level++){
    const stars=scale(g,level).stars
    assert.equal(new Set(stars.map(s=>s.name)).size,32)
    for(const a of stars) for(const id of a.links){
      if(a.id>id) continue
      const b=stars[id]
      const x=b.x-a.x, y=b.y-a.y
      for(const p of stars){
        if(a===p || b===p) continue
        assert.ok(Math.hypot(a.x-p.x,a.y-p.y)>=100)
        const f=Math.max(0,Math.min(1,((p.x-a.x)*x+(p.y-a.y)*y)/(x*x+y*y)))
        assert.ok(Math.hypot(p.x-a.x-f*x,p.y-a.y-f*y)>=39.99)
      }
    }
  }
  assert.deepEqual(scale(g,2).stars,before)
})

test('regional belts keep the approach open and restore exact rock damage',()=>{
  const g=universe()
  enter(g,'6')
  for(const s of g.stars){
    const w=belt(g,s)
    assert.deepEqual(w,belt(g,s))
    assert.equal(target(w,w.players[0]),w.rocks[0])
    assert.ok(w.rocks.length>=10 && w.rocks.length<=28)
    for(const [i,a] of w.rocks.entries()){
      assert.equal(a.maxHp,Math.round(a.r*2.4))
      for(const b of [...w.npcs,...w.rocks.slice(i+1)])
        assert.ok(Math.hypot(a.x-b.x,a.y-b.y)>a.r+b.r+20)
    }
  }
  g.belts[0]=belt(g,g.stars[0])
  g.belts[0].rocks[0].hp=5
  enter(g,'')
  const saved=JSON.parse(JSON.stringify(g))
  enter(saved,'6')
  assert.equal(saved.belts[0].rocks[0].hp,5)
})
