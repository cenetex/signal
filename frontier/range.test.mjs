import test from 'node:test'
import assert from 'node:assert/strict'
import { makeField, bay, flyField, fieldGuide, missionKind, setTraffic, bindDepot } from './range.mjs'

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
  bindDepot(f,{ferrite:2})
  const load=advance(f,240,{thrust:1,action:true})
  assert.equal(load.length,1)
  assert.ok(!('units' in load[0]))
  assert.equal(f.cargo,2)
  assert.equal(fieldGuide(f).goal,f.ports[0])
  advance(f,105,{brake:true})
  flyField(f,{})
  const unload=advance(f,650,{brake:true,action:true})
  assert.deepEqual(unload.map(e=>[e.ore,e.credits,e.mineral]),[[2,10,'ferrite']])
  assert.equal(f.stock.ferrite,0)
  assert.equal(f.cargo,0)
})

test('outer liners can refine loads, resume and collect exactly one payment',()=>{
  const f=launch(4,7,96)
  bindDepot(f,{copper:5})
  const meet=(f,i)=>{
    const {x,y}=f.ports[i]
    Object.assign(f.ship,{x,y})
    return flyField(f,{action:true})
  }
  assert.ok(!('units' in meet(f,4)))
  assert.equal(f.cargo,5)
  assert.ok(!('units' in meet(f,3)))
  assert.ok(f.refined)
  const restored=resume(f)
  const delivery=meet(restored,0)
  assert.equal(delivery.credits,45)
  assert.equal(delivery.mineral,'copper')
  assert.equal(delivery.refined,true)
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
  assert.equal(pay[0].units,1)
  advance(saved,230,{action:true})
  assert.deepEqual(f,saved)
  const failure=advance(missed,450)[0]
  assert.ok(!('credits' in failure) && !('units' in failure))
  assert.equal(fieldGuide(f).verb,'Patrol')
  advance(f,420)
  assert.equal(fieldGuide(f).goal.kind,'raider')
})

test('the three jobs repeat at depth and the first raider crosses gun range',()=>{
  for(const depth of [0,3,99,9999]){
    assert.equal(missionKind(depth+1),'freight')
    assert.equal(missionKind(depth+2),'patrol')
    assert.equal(missionKind(depth+3),'recovery')
    const patrol=launch(depth+2,depth+1)
    assert.equal(advance(patrol,400,{action:true})[0].units,1)
  }
})

test('a disabled convoy holds position and only a returned drive core counts',()=>{
  const f=launch(3)
  const target=fieldGuide(f).goal
  assert.equal(target.disabled,true)
  const start=resume(target)
  assert.deepEqual(advance(f,120,{action:true}),[])
  assert.deepEqual(target,start)
  Object.assign(f.ship,{x:target.x,y:target.y})
  const salvage=flyField(f,{action:true})
  assert.ok(!('credits' in salvage) && !('units' in salvage))
  assert.equal(f.runs,0)
  assert.equal(f.core,target.name)
  assert.equal(target.disabled,false)
  const restored=resume(f)
  assert.equal(flyField(restored,{action:true}),null)
  const goal=fieldGuide(restored).goal
  assert.equal(goal,restored.ports[0])
  Object.assign(restored.ship,{x:goal.x,y:goal.y})
  const delivered=flyField(restored,{action:true})
  assert.equal(delivered.units,1)
  assert.equal(delivered.credits,24)
  assert.equal(restored.runs,1)
  assert.equal(restored.core,null)
  assert.equal(flyField(restored,{action:true}),null)
  const next=fieldGuide(restored).goal
  assert.ok(next.disabled && next.name!==target.name)
})

test('saved patrol fields adopt their new job without replacing the pilot',()=>{
  for(const level of [3,4,5]){
    const f=resume(launch(2))
    delete f.mission
    f.level=f.ship.level=level
    f.runs=4
    f.ship.x=234
    const guide=fieldGuide(f)
    assert.equal(guide.goal.kind,level===3?'hauler':level===4?'mine':'raider')
    assert.equal(f.traffic.filter(n=>n.disabled).length,level===3?1:0)
    assert.equal(f.traffic.some(n=>n.kind==='raider'),level===5)
    const copy=resume(f)
    fieldGuide(copy)
    assert.deepEqual(copy,f)
    assert.equal(f.ship.x,234)
    assert.equal(f.runs,4)
  }
})

const shipment={id:'crossing-1',from:'Prospect',to:'Brindle',captain:'Osprey',cargo:4,progress:0}
const region={kind:'frontier',name:'Prospect',seed:9}
test('the active watch projects the same cargo at every layer, ending synthetic patrols',()=>{
  for(let n=1;n<=6;n++){
    const f=launch(n)
    setTraffic(f,shipment,region)
    assert.ok(!f.traffic.some(n=>n.kind==='raider'))
    assert.equal(f.convoy.pilot.name,'Osprey')
    assert.equal(f.convoy.cargo,4)
    assert.equal(f.convoy.pilot.x,f.ports[0].x)
    const far=f.ports[f.convoy.pilot.from]
    setTraffic(f,{...shipment,progress:1},region)
    assert.equal(f.convoy.pilot.x,far.x)
    setTraffic(f,null,region)
    assert.equal(f.convoy,null)
    if(f.mission==='patrol'){
      assert.match(fieldGuide(f).hint,/supply routes/)
      assert.deepEqual(advance(f,450,{action:true}),[])
    }
  }
})

test('escort requires a rendezvous and fires a single receipt even after a reload',()=>{
  for(const threat of [true,false]){
    const f=launch(2)
    const manifest={...shipment,threat}
    setTraffic(f,manifest,region)
    const p=f.convoy.pilot
    assert.equal(fieldGuide(f).goal.name,p.name)
    Object.assign(f.ship,{x:p.x,y:p.y})
    assert.deepEqual(advance(f,40,{action:true}),[])
    const saved=resume(f)
    setTraffic(saved,{...manifest,progress:f.convoy.progress},region)
    const [receipt]=advance(saved,40,{action:true})
    assert.equal(receipt.protectedId,manifest.id)
    assert.equal(saved.runs,1)
    setTraffic(saved,{...manifest,protected:true},region)
    assert.deepEqual(advance(saved,2400,{action:true}),[])
    assert.equal(saved.runs,1)
  }
})

test('a moving patrol can cut off the attacker, while idling cannot farm the opening',()=>{
  for(let seed=1;seed<=6;seed++){
    const f=launch(2,seed)
    setTraffic(f,{...shipment,threat:true,progress:.33},region)
    const idle=resume(f)
    const {x,y}=f.convoy.attacker
    Object.assign(f.ship,{x,y})
    const [receipt]=advance(f,60,{action:true})
    assert.equal(receipt.protectedId,shipment.id)
    const misses=advance(idle,1080,{action:true})
    assert.deepEqual(misses.map(r=>r.missedId),[shipment.id])
    assert.equal(idle.runs,0)
  }
})

test('deep layers expand and put their wrecks and exchanges on different bearings',()=>{
  const low=launch(3),deep=launch(15)
  assert.ok(deep.radius>low.radius && deep.ports.length>low.ports.length)
  assert.notDeepEqual(fieldGuide(low).goal,fieldGuide(deep).goal)
  assert.notDeepEqual(bay(low),bay(deep))
  assert.notEqual(low.ports[0].y,deep.ports[0].y)
})
