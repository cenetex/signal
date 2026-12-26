import test from 'node:test'
import assert from 'node:assert/strict'
import { makeField, flyField, bay } from './range.mjs'

const launch=()=>makeField(37,{level:1,rig:true,modules:['anchor']})
function advance(f,n,input={}){
  while(n--) flyField(f,input)
}

test('rig starts tethered off the launch lane, thrust casts off, braking latches again',()=>{
  const f=launch(),p=f.ship,rock=f.anchorRock
  assert.ok(p.anchored && f.rocks.includes(rock))
  advance(f,30,{brake:true})
  assert.equal(p.x,0)
  flyField(f,{thrust:1})
  assert.ok(!p.anchored && p.vx>0)
  assert.equal(f.anchorRock,null)
  advance(f,30,{brake:true})
  assert.ok(p.anchored && !p.reverse && !p.vx)
  assert.equal(f.anchorRock,rock)
  for(let i=0;i<240 && p.x<bay(f).x;i++) flyField(f,{thrust:1})
  assert.ok(p.x>=bay(f).x && p.y===0)
  advance(f,240,{brake:true})
  assert.ok(!p.anchored && !p.vx)
})

test('ordinary ships need an anchor and a stationary rock in reach',()=>{
  for(const modules of [[],['anchor']]){
    const f=makeField(1,{level:1,modules})
    assert.ok(!f.rocks.some(a=>a.drifter))
    const near={x:128,y:0,r:40}
    f.rocks=[{x:170,y:0,r:40},near]
    flyField(f,{brake:true})
    if(!modules.length){
      assert.ok(f.ship.reverse && !f.ship.anchored)
      continue
    }
    assert.equal(f.anchorRock,near)
    f.ship.modules=[]
    flyField(f)
    assert.ok(!f.ship.anchored)
  }
})

test('crossing warns, breaks the tether and recoils without dragging the rig',()=>{
  const f=launch(),p=f.ship,d=f.rocks.find(a=>a.drifter)
  assert.equal(f.warning,'')
  advance(f,12*60)
  assert.match(f.warning,/Impact in 11s/)
  const saved=JSON.parse(JSON.stringify(f))
  advance(f,11*60)
  advance(saved,11*60)
  assert.deepEqual(saved,f)
  assert.ok(!p.anchored && !f.anchorRock && !f.warning)
  assert.ok(p.vx>0 && p.vy<0 && d.vx<0 && d.vy>0)
  advance(f,6*60)
  assert.ok(p.x<180 && !d.hit && !f.warning)
})

test('a pilot can clear the predicted collision by flying straight ahead',()=>{
  const f=launch()
  advance(f,21*60)
  assert.ok(f.warning)
  advance(f,90,{thrust:1})
  assert.equal(f.warning,'')
  advance(f,180,{brake:true})
  assert.equal(f.ship.y,0)
})
