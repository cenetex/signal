import { test } from 'node:test'
import assert from 'node:assert/strict'
import { universe, enter } from './scales.mjs'
import { deliver, industry, collect, resolveWork } from './economy.mjs'
import { deposit, startProject } from './yards.mjs'
import { pulse } from './society.mjs'
import { active, layer, dock, inReach, latch, undock, castOff, takeWatch, projectView, registerFleet, serve } from './descent.mjs'

function fleet(){
  const g=universe()
  g.ships=Array.from({length:7},(_,i)=>({id:'h-'+i,level:i+1,name:'Ship '+i,owner:g.faction,capacity:48}))
  return g
}
const tug=()=>({x:192,y:0,vx:21,vy:-8,angle:0})

test('only a free hull in the adjacent bay can descend',()=>{
  const g=fleet(),p=tug()
  for(const blocked of [{x:-1000},{tow:14},{beam:33},{respawn:8}])
    assert.equal(latch(g,{...p,...blocked}),false)
  assert.equal(undock(g,p),false)
  assert.equal(latch(g,p),true)
  assert.equal(p.vx,0)
  assert.equal(dock(g).level,2)
  assert.equal(latch(g,p),false)
  assert.equal(layer(g),1)
  g.voyage={phase:'warp'}
  assert.equal(undock(g,p),false)
})

test('one undock per layer preserves freight, parked ships and tug control after reload',()=>{
  let g=fleet()
  const p=tug()
  for(let n=1;n<=7;n++){
    if(active(g)){
      const {x,y}=dock(g)
      Object.assign(active(g).ship,{x,y,vx:20})
    }
    assert.equal(latch(g,p),true)
    assert.equal(layer(g),n)
    if(n===1) active(g).cargo=4
  }
  g=JSON.parse(JSON.stringify(g))
  for(let n=6;n>=0;n--){
    assert.equal(undock(g,p),true)
    assert.equal(layer(g),n)
    const child=active(g)?.ship??p
    assert.equal(child.vx,0)
    assert.ok(inReach(child,dock(g)))
  }
  assert.ok(p.grace>0)
  assert.equal(latch(g,p),true)
  assert.equal(active(g).cargo,4)
})

test('launching after a sector jump uses the destination bays in order',()=>{
  const g=fleet(),p=tug()
  latch(g,p)
  active(g).cargo=4
  active(g).ship.x=dock(g).x
  latch(g,p)
  const v={...active(g).ship,commandDepth:2,name:'North Wind'}
  castOff(g)
  enter(g,'1')
  takeWatch(g,v)
  assert.equal(layer(g),2)
  assert.equal(active(g).ship.name,v.name)
  undock(g,p)
  assert.equal(dock(g).name,v.name)
  assert.equal(active(g).cargo,0)
  assert.ok(inReach(active(g).ship,dock(g)))
  p.x=-1900
  undock(g,p)
  assert.ok(inReach(p,dock(g)))
  enter(g,'')
  latch(g,p)
  assert.equal(active(g).cargo,4)
})

test('craft a carrier, arm the warship and surface to finish the first citadel',()=>{
  let g=universe()
  const p=tug()
  assert.ok(dock(g).building)
  assert.equal(latch(g,p),false)
  takeWatch(g,{level:1,commandDepth:0})
  assert.equal(layer(g),0)
  const before=g.stars[g.location].development
  assert.match(deliver(g,'ore'),/Carrier.*launched/)
  assert.equal(g.stars[0].development,Math.min(3,before+1))
  assert.equal(g.stars[0].escort,3)
  assert.equal(latch(g,p),true)
  const shift=()=>{pulse(g);industry(g)}
  startProject(g,2)
  for(const [key,n] of Object.entries({ferrite:7,copper:4})) deposit(g,g.stars[0],key,n)
  for(let i=0;i<10;i++) shift()
  assert.equal(projectView(g).need,'silica')
  assert.ok(dock(g).progress<1)
  active(g).ship.x=dock(g).x
  assert.equal(latch(g,p),false)
  deliver(g,'ore',2,'silica')
  for(let i=0;i<5;i++) shift()
  assert.equal(latch(g,p),true)
  startProject(g,3)
  for(const [key,n] of Object.entries({frame:6,motor:5,controller:5,gas:1})) deposit(g,g.stars[0],key,n)
  for(let i=0;i<9;i++) shift()
  assert.equal(projectView(g).progress,1)
  assert.match(projectView(g).requires,/survey/)
  g.routes=[{active:true,from:0,to:5,delivered:1}]
  assert.match(projectView(g).requires,/Escort/)
  serve(g)
  assert.match(projectView(g).requires,/Carrier/)
  assert.equal(g.ships.length,2)
  g=JSON.parse(JSON.stringify(g))
  undock(g,p)
  resolveWork(g,p,{ore:1,mineral:'copper'})
  assert.equal(g.stars[0].citadel,true)
  assert.equal(g.ships[2].level,3)
  assert.equal(collect(g,p),'')
  assert.equal(latch(g,p),true)
  assert.equal(dock(g).building,undefined)
})

test('older captains retain command on subsequent undocks',()=>{
  const g=fleet(),p=tug()
  latch(g,p)
  delete g.ships
  registerFleet(g)
  registerFleet(g)
  assert.equal(g.ships.length,1)
  undock(g,p)
  assert.equal(latch(g,p),true)
})
