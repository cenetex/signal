import test from 'node:test'
import assert from 'node:assert/strict'
import { createWorld } from './sim.mjs'
import { stamp } from './assembly.mjs'
import { drawLine, lineShip } from './lineart.mjs'

test('all freight routes return to the press and avoid earlier stations',()=>{
  const w=createWorld()
  const {origin}=w.line
  delete w.line
  assert.equal(lineShip(w),null)
  for(let target=1;target<w.stations.length;target++){
    const l=w.line={origin,phase:'assembly',progress:0,target}
    const berth=lineShip(w)
    for(let step=0;step<=40;step++){
      Object.assign(l,{phase:'outbound',progress:step/40})
      const a=lineShip(w)
      for(let i=0;i<target;i++) assert.ok(Math.hypot(a.x-w.stations[i].x,a.y-w.stations[i].y)>90)
      Object.assign(l,{phase:'return',progress:1-step/40})
      const b=lineShip(w)
      assert.ok(Math.hypot(a.x-b.x,a.y-b.y)<1e-8)
    }
    Object.assign(l,{phase:'return',progress:1})
    assert.equal(lineShip(w).x,berth.x)
    assert.equal(lineShip(w).y,berth.y)
    l.phase='waiting'
    assert.equal(lineShip(w),null)
  }
})

test('construction carries a frame, later trips use cargo racks and return with ore',t=>{
  const previous=globalThis.document
  const noop=()=>{}
  globalThis.document={createElement(){
    return {getContext(){return new Proxy({canvas:this},{get:(o,k)=>o[k]??noop})}}
  }}
  t.after(()=>{
    if(previous===undefined) delete globalThis.document
    else globalThis.document=previous
  })
  const w=createWorld()
  w.line={origin:{x:192,y:0},phase:'outbound',progress:.5,target:1,freight:'copper'}
  const images=[], colors=[]
  let depth=0
  const c={globalAlpha:1,save(){depth++},restore(){depth--},translate:noop,rotate:noop,
    fillRect(){colors.push(this.fillStyle)},drawImage(image){images.push(image)}}
  drawLine(c,w,0)
  assert.equal(images.at(-1),stamp('frame'))
  w.stage=1
  w.stations[1].online=true
  drawLine(c,w,0)
  assert.equal(images.at(-1),stamp('cargo'))
  assert.ok(images.includes(stamp('drill')))
  assert.ok(!colors.includes('#ffbc47'))
  w.line.phase='return'
  drawLine(c,w,0)
  assert.ok(colors.includes('#ffbc47'))
  assert.equal(depth,0)
})
