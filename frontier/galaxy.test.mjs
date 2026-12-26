import assert from 'node:assert/strict'
import test from 'node:test'
import { galaxy, rng } from './galaxy.mjs'

function distances(map,home) {
  const d = new Map([[home,0]])
  for (const [id,hops] of d)
    for (const next of map[id].links) if (!d.has(next)) d.set(next,hops+1)
  return d
}

test('seeded charts replay without sharing mutable objects',()=>{
  const a = galaxy(0)
  assert.deepEqual(a,galaxy(0))
  a[0].links.pop()
  assert.equal(galaxy(0)[0].links.length,3)
  assert.notDeepEqual(galaxy(1),galaxy(2))
  const first = rng(33), second = rng(33)
  for(let i=0;i<250;i++) {
    const n=first()
    assert.ok(n>=0 && n<1)
    assert.equal(second(),n)
  }
})

test('all four homes offer equal first choices and a route to the core',()=>{
  for (let seed=0;seed<200;seed++) {
    const map = galaxy(seed)
    assert.equal(map.length,32)
    assert.equal(map[0].name,'Prospect')
    assert.equal(new Set(map.map(s=>s.name)).size,32)
    assert.equal(new Set(map.map(s=>s.type)).size,6)
    const ruins = map.filter(s=>s.relic)
    const core = map.filter(s=>s.ore+s.science+s.food===6)
    assert.equal(ruins.length,6)
    assert.equal(core.length,4)
    for (const home of map.slice(0,4)) {
      const d = distances(map,home.id)
      assert.equal(d.size,map.length)
      assert.equal(Math.min(...ruins.map(s=>d.get(s.id))),2)
      assert.equal(Math.min(...core.map(s=>d.get(s.id))),3)
      assert.equal(home.links.length,3)
      for (const k of ['ore','food','science']) {
        assert.ok(home.links.some(id=>map[id][k]>=2))
        assert.equal(home.links.reduce((n,id)=>n+map[id][k],0),
          map[0].links.reduce((n,id)=>n+map[id][k],0))
      }
      for (const rival of map.slice(0,4)) if (rival!==home) assert.ok(d.get(rival.id)>=5)
    }
    map.forEach((s,i)=>{
      assert.equal(s.id,i)
      assert.match(s.color,/^#[a-f0-9]{6}$/)
      for (const n of [s.ore,s.food,s.science]) assert.ok(Number.isInteger(n) && n>=0 && n<=3)
      assert.ok(s.links.length>=2)
      assert.equal(s.links.length,new Set(s.links).size)
      for (const id of s.links) {
        assert.notEqual(id,i)
        assert.ok(map[id].links.includes(i))
      }
    })
  }
})

function orientation(a,b,p) {
  return (b.x-a.x)*(p.y-a.y)-(b.y-a.y)*(p.x-a.x)
}

test('chart has label space, no lane crossings or false junctions',()=>{
  for(let seed=0;seed<200;seed++) {
    const map = galaxy(seed), lanes=[]
    for (const a of map) {
      assert.ok(a.x>=55 && a.x<=945 && a.y>=55 && a.y<=605)
      for(const b of map) if (b.id>a.id) assert.ok((a.x-b.x)**2+(a.y-b.y)**2>=100**2)
      for (const id of a.links) {
        if (id<a.id) continue
        const b=map[id]
        for(const [c,d] of lanes) {
          if (c===a || c===b || d===a || d===b) continue
          assert.ok(orientation(a,b,c)*orientation(a,b,d)>0 || orientation(c,d,a)*orientation(c,d,b)>0)
        }
        for(const p of map) {
          if (p===a || p===b) continue
          const dx=b.x-a.x, dy=b.y-a.y
          const t=((p.x-a.x)*dx+(p.y-a.y)*dy)/(dx*dx+dy*dy)
          if (t>0 && t<1) assert.ok(Math.hypot(a.x+dx*t-p.x,a.y+dy*t-p.y)>=40)
        }
        lanes.push([a,b])
      }
    }
  }
})
