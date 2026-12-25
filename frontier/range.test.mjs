import test from 'node:test'
import assert from 'node:assert/strict'
import { makeField, bay, flyField, fieldGuide } from './range.mjs'

const launch=(level=1,seed=7,capacity=48)=>makeField(seed,{level,capacity,
  name:'Sparrow',flag:1,color:'#ffaa88',loaded:22})
function advance(f,n,input={}){
  const news=[]
  for(let i=0;i<n;i++){
    const event=flyField(f,input)
    if(event) news.push(event)
  }
  return news
}
const resume=f=>JSON.parse(JSON.stringify(f))

test('the next bay is reachable along a clear run at every depth',()=>{
  for(const level of [1,2,3,20,1000]){
    const f=launch(level),target=bay(f)
    assert.deepEqual(launch(level),f)
    assert.notDeepEqual(f.ports,launch(level,9).ports)
    assert.equal(new Set(f.ports.map(p=>p.name)).size,f.ports.length)
    for(const rock of f.rocks)
      assert.ok(Math.hypot(rock.x-target.x,rock.y-target.y)>rock.r+430)
    for(let i=0;i<210 && f.ship.x<target.x;i++) flyField(f,{thrust:1,boost:true})
    assert.ok(Math.abs(f.ship.x-target.x)<10)
    assert.equal(f.ship.y,target.y)
  }
})

test('turning preserves momentum, braking latches, reverse release stops drift',()=>{
  const f=launch(),p=f.ship
  advance(f,40,{thrust:1,boost:true})
  const vx=p.vx
  advance(f,45,{turn:1})
  assert.ok(p.angle>1 && p.vx>vx*.7 && p.vy===0)
  advance(f,120,{brake:true})
  assert.ok(!p.reverse && !p.vx && !p.vy)
  flyField(f,{})
  advance(f,30,{brake:true})
  assert.ok(p.reverse && p.vy<0)
  advance(f,25)
  const rest=[p.x,p.y]
  advance(f,90)
  assert.deepEqual([p.x,p.y],rest)
})

test('rock contact reflects the normal without killing the ship or erasing lateral motion',()=>{
  const f=launch()
  f.rocks=[{x:97,y:0,r:32}]
  Object.assign(f.ship,{vx:180,vy:65})
  flyField(f,{})
  assert.ok(f.ship.vx<0 && f.ship.vy>60 && f.rocks[0].hit)
  assert.ok(Math.hypot(97-f.ship.x,f.ship.y)>=97-1e-8)
})

test('one uninterrupted flight can load a convoy and reverse to the exchange',()=>{
  const f=launch()
  const load=advance(f,240,{thrust:1,action:true})
  assert.equal(load.length,1)
  assert.equal(f.cargo,2)
  assert.equal(fieldGuide(f).goal,f.ports[0])
  advance(f,105,{brake:true})
  flyField(f,{})
  const unload=advance(f,650,{brake:true,action:true})
  assert.deepEqual(unload.map(e=>[e.ore,e.credits]),[[2,10]])
  assert.equal(f.cargo,0)
})

test('outer liners can refine loads, resume and collect exactly one payment',()=>{
  const f=launch(1,7,96)
  const meet=(f,i)=>{
    const {x,y}=f.ports[i]
    Object.assign(f.ship,{x,y})
    return flyField(f,{action:true})
  }
  meet(f,4)
  assert.equal(f.cargo,5)
  meet(f,3)
  assert.ok(f.refined)
  const restored=resume(f)
  assert.equal(meet(restored,0).credits,45)
  assert.equal(meet(restored,0),null)
  assert.equal(meet(restored,4),null)
})

test('a patrol can save a hauler, while a missed interception sends it back empty',()=>{
  const f=launch(2)
  assert.equal(fieldGuide(f).goal.kind,'raider')
  const missed=resume(f)
  advance(f,220,{action:true})
  const saved=resume(f)
  const pay=advance(f,230,{action:true})
  assert.equal(pay.length,1)
  assert.equal(pay[0].credits,18)
  advance(saved,230,{action:true})
  assert.deepEqual(f,saved)
  assert.equal(advance(missed,450)[0].credits,undefined)
  assert.equal(fieldGuide(f).verb,'Patrol')
  advance(f,420)
  assert.equal(fieldGuide(f).goal.kind,'raider')
})
