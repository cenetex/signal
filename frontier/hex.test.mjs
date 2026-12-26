import test from 'node:test'
import assert from 'node:assert/strict'
import { adjacent, hexPoint } from './hex.mjs'
import { checkLayout, performanceOf } from './parts.mjs'
import { rank } from './classes.mjs'
import { deliver } from './economy.mjs'
import { universe, scale } from './scales.mjs'
import { dock, latch, undock, registerFleet } from './descent.mjs'

test('all six sides connect symmetrically above and below the centre',()=>{
  for(const y of [-1,0,1]){
    const a={x:0,y}, p=hexPoint(a.x,a.y)
    let count=0
    for(let j=-2;j<=2;j++) for(let i=-2;i<=2;i++){
      const b={x:i,y:j}, q=hexPoint(i,j)
      const connected=adjacent(a,b)
      assert.equal(connected,adjacent(b,a))
      assert.equal(connected,Math.abs(Math.hypot(p.x-q.x,p.y-q.y)-1)<1e-8)
      if(connected) count++
    }
    assert.equal(count,6)
  }
})

test('an offset diagonal joint holds, a corner gap fails, symmetric drives turn equally',()=>{
  const core=[{x:0,y:0,kind:'bridge'},{x:1,y:0,kind:'hangar'}]
  const at=(x,y)=>[...core,{x,y,kind:'drive'}]
  assert.equal(checkLayout(at(-1,-1)),'')
  assert.equal(checkLayout(at(-1,1)),'')
  assert.match(checkLayout(at(-2,1)),/Connect/)
  assert.equal(performanceOf(at(-1,-1)).turn,performanceOf(at(0,1)).turn)
})

test('class names determine the adjacent command, independent of module count',()=>{
  const g=universe(),pilot={x:192,y:0}
  g.ships=Array.from({length:18},(_,i)=>({id:'own'+i,name:'Brindle Tier '+(i+1),level:i+1,owner:0,capacity:48}))
  registerFleet(g)
  for(const ship of g.ships){
    const b=dock(g)
    const p=g.helms?.at(-1)?.ship??pilot
    Object.assign(p,{x:b.x,y:b.y})
    assert.equal(b.name,'Brindle '+rank(ship.level))
    assert.doesNotMatch(scale(g,ship.level).areaName,/Scale|Tier/)
    assert.ok(latch(g,pilot))
    assert.equal(g.helms.at(-1).ship.id,ship.id)
  }
  for(let i=g.ships.length;i;i--){
    assert.ok(undock(g,pilot))
    assert.equal(dock(g).id,g.ships[i-1].id)
  }
  assert.equal(new Set(Array.from({length:1000},(_,n)=>rank(n))).size,1000)
})

test('the derelict keeps its shape when repaired and boarded',()=>{
  const g=universe(),before=dock(g)
  assert.ok(before.layout.some(t=>t.kind==='refinery'))
  deliver(g,'ore')
  assert.deepEqual(dock(g).layout,before.layout)
  assert.ok(latch(g,before))
  assert.deepEqual(g.helms[0].ship.layout,before.layout)
})
