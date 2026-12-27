import assert from 'node:assert/strict'
import test from 'node:test'
import { createWorld, addPlayer, step, DT } from './sim.mjs'
import { follow, flightInput } from './flight.mjs'

function trial() {
  const w=createWorld()
  const p=addPlayer(w,'test','Pilot')
  w.rocks=[]
  const run=(n,input)=>{ for (let i=0;i<n;i++) step(w,{test:input}) }
  return {p,run,w}
}

test('a turn rotates in place, then steers only new thrust while the hull drifts',()=>{
  const {p,run}=trial()
  run(34,{turn:1})
  assert.equal(p.x,192)
  assert.equal(p.y,0)
  assert.ok(Math.abs(p.angle-Math.PI/2)<0.02)
  run(25,{thrust:1})
  const before=p.vy
  run(34,{turn:-1})
  assert.ok(Math.abs(p.angle)<1e-6)
  assert.ok(p.vy>0.75*before)
  assert.ok(Math.abs(p.vx)<2)
  run(10,{thrust:1})
  assert.ok(p.vx>45 && p.vy>70)
})

test('braking cancels lateral drift, holds still, then a fresh press reverses',()=>{
  const {p,run,w}=trial()
  p.vy=60
  run(4,{brake:true})
  const copy=JSON.parse(JSON.stringify(w))
  for(let i=0;i<55;i++) step(copy,{test:{brake:true}})
  run(55,{brake:true})
  assert.deepEqual(w,copy)
  assert.ok(!p.reverse && !p.vx && !p.vy)
  run(1,{})
  run(10,{brake:true})
  assert.ok(p.reverse && p.vx < -25 && !p.vy)
  run(50,{park:true})
  assert.ok(!p.reverse && !p.vx && !p.vy)
})

test('boost kicks, then tapers and coasts without snapping to cruise speed',()=>{
  const {p,run}=trial()
  run(1,{boost:true})
  assert.equal(p.vx,0)
  run(1,{boost:true,thrust:1})
  assert.ok(p.vx>9.6)
  run(52,{boost:true,thrust:1})
  assert.ok(p.vx>300)
  const vx=p.vx
  run(1,{})
  assert.ok(p.vx>vx*0.99 && p.vx<vx && !p.boost)
})

test('separate steering and throttle inputs can be combined without diagonal scaling',()=>{
  const cmd = flightInput(new Set(['ArrowRight','ArrowUp','ShiftLeft']), new Set())
  assert.deepEqual(cmd,{turn:1,thrust:1,boost:true,brake:false})
  assert.deepEqual(flightInput(new Set(),new Set(['boost','right'])),cmd)
  assert.equal(flightInput(new Set(['KeyA']),new Set()).thrust,0)
  assert.ok(flightInput(new Set(['KeyS']),new Set()).brake)
})

test('the camera stays put on short burns, follows a run, then resets on respawn',()=>{
  for (const [width,height] of [[1280,720],[390,844]]) {
    const camera={width,height,zoom:1,x:0,y:0,reset:true}
    const p={x:0,y:0,vx:200,vy:0}
    const tick=()=>follow(camera,p,DT,width<660)
    tick()
    p.x=35
    tick()
    assert.equal(camera.x,0)
    for(let i=0;i<240;i++) {
      p.x+=p.vx*DT
      tick()
      assert.ok(Math.abs(p.x-camera.x)<width*0.35)
    }
    assert.ok(camera.x>p.x)
    p.x=0
    tick()
    assert.equal(camera.x,0)
  }
})

test('releasing reverse stops the first delivery within reach of the coil',()=>{
  const w=createWorld(), p=addPlayer(w,'test','Pilot')
  const run=(n,input)=>{ for(let i=0;i<n;i++) step(w,{test:input}) }
  run(80,{action:true})
  run(96,{brake:true})
  assert.equal(p.credits,12)
  assert.ok(p.reverse && p.vx < -180)
  const release=p.x
  run(1,{})
  assert.ok(!p.reverse && p.braking)
  const copy=JSON.parse(JSON.stringify(w))
  run(24,{})
  for(let i=0;i<24;i++) step(copy)
  assert.deepEqual(w,copy)
  assert.ok(!p.vx && !p.vy && !p.braking)
  assert.ok(release-p.x>0 && release-p.x<36)
  const stopped=p.x
  run(60,{})
  assert.equal(p.x,stopped)
  run(1,{action:true})
  assert.equal(p.tow,w.rocks.find(a=>a.kind==='coil').id)
})

test('a reverse tap settles, while a new thrust command takes over immediately',()=>{
  const {p,run}=trial()
  run(6,{brake:true})
  const x=p.x
  run(3,{})
  assert.equal(p.vx,0)
  assert.ok(x-p.x<0.5)
  run(18,{brake:true,turn:1})
  run(1,{})
  assert.ok(p.braking)
  run(1,{thrust:1})
  assert.ok(p.thrust && !p.braking && !p.stopping)
  run(1,{})
  assert.ok(!p.braking && p.vx<0)
})

test('a low-speed brake press stops without engaging reverse',()=>{
  const {p,run}=trial()
  p.vx=1
  run(10,{brake:true})
  assert.ok(!p.reverse && p.braking)
  assert.equal(p.x,192)
  run(1,{})
  run(1,{brake:true})
  assert.ok(p.reverse && p.vx<0)
})
