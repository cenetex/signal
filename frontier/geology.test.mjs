import assert from 'node:assert/strict'
import test from 'node:test'
import { belt } from './belts.mjs'
import { galaxy } from './galaxy.mjs'
import { configureGeology, deposits, lockHint, mineralColor } from './geology.mjs'
import { addPlayer, createWorld, step, target } from './sim.mjs'

test('each surveyed deposit is present in the belt and the first Prospect cut is ferrite',()=>{
  const colors=new Set()
  for(const seed of [7,300]) for(const star of galaxy(seed)){
    const world=belt({seed},star)
    configureGeology(world,star,1)
    assert.equal(target(world,world.players[0])?.mineral,deposits(star)[0])
    assert.deepEqual(new Set(world.rocks.map(r=>r.mineral)),new Set(deposits(star)))
    assert.ok(world.rocks.filter(r=>r.mineral==='jewel').length<=1)
    for(const body of world.rocks) colors.add(mineralColor(body))
  }
  assert.equal(colors.size,5)
  const home=createWorld(), p=addPlayer(home,'local','Rook')
  configureGeology(home,galaxy()[0],0)
  assert.equal(target(home,p).mineral,'ferrite')
  for(const key of ['copper','silica'])
    assert.ok(home.rocks.some(a=>a.mineral===key && Math.hypot(a.x,a.y)<300))
})

for(const [key,id,level] of [['copper',5,0],['silica',4,0],['gas',5,2],['jewel',4,3]]){
  test(key+' retains its identity from extraction through reload, tow and sale',()=>{
    const star=galaxy()[id]
    const field=belt({seed:7},star)
    configureGeology(field,star,0)
    const body=field.rocks.find(a=>a.mineral===key)
    const pilot=field.players[0]
    // Isolate this one seam without changing its generated yield.
    field.npcs=[]
    field.rocks=[body]
    Object.assign(body,{x:302,y:0})
    Object.assign(pilot,{x:192,y:0})
    const cut=w=>step(w,{local:{action:true}})
    if(level){
      configureGeology(field,star,level-1)
      cut(field)
      assert.equal(body.hp,body.maxHp)
      assert.match(field.events.at(-1).text,/unlock/)
      step(field)
      configureGeology(field,star,level)
    }
    if(key==='gas'){
      cut(field)
      assert.equal(body.hp,body.maxHp)
      assert.match(lockHint(field,body,pilot),/cloud/)
      pilot.x=302
      step(field)
      assert.equal(pilot.x,302)
    }
    cut(field)
    assert.ok(body.hp<body.maxHp)
    const restored=JSON.parse(JSON.stringify(field))
    configureGeology(restored,star,level)
    const captain=restored.players[0]
    for(let i=0;i<180 && !captain.tow;i++) cut(restored)
    const ore=restored.rocks.find(a=>a.id===captain.tow)
    assert.equal(ore.mineral,key)
    assert.equal(restored.rocks.filter(a=>a.mineral===key).length,key==='jewel'?1:2)
    Object.assign(ore,{x:20,y:0})
    captain.x=40
    step(restored)
    assert.equal(restored.events.find(e=>e.type==='sell').mineral,key)
    assert.equal(captain.tow,null)
  })
}
