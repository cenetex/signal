import test from 'node:test'
import assert from 'node:assert/strict'
import { universe, enter } from './scales.mjs'
import { receiveFreight } from './yards.mjs'
import { deed } from './society.mjs'
import { passage, reserve, forecast, charter } from './passage.mjs'

const p={x:0,y:0}
function ready(){
  const g=universe()
  g.ships=[1,2].map(level=>({id:'f'+level,name:'Moth '+level,level,
    capacity:48,color:'#8ce7db',owner:0}))
  g.stars[0].stock=12
  receiveFreight(g,6)
  receiveFreight(g,2,'copper')
  return g
}
test('private launch holds for the pilot, loads one commodity at boarding and reloads in flight',()=>{
  const g=ready(), order={id:'f1',freight:true,mineral:'copper'}
  assert.ok(!reserve(g,4,p,2,order))
  assert.ok(!reserve(g,4,p,1,{id:'fake'}))
  assert.ok(reserve(g,4,p,1,order))
  assert.equal(g.voyage.freight,2)
  assert.match(forecast(g,p,false).title,/Command Moth/)
  for(let i=0;i<1200;i++) assert.equal(passage(g,p,{}),undefined)
  assert.ok(reserve(g,null,p))
  assert.equal(g.stars[0].stock,12)
  reserve(g,4,p,1,order)
  assert.equal(g.stars[0].yard.copper,2)
  // A workshop used one coil lot between reservation and departure.
  g.stars[0].yard.copper--
  passage(g,p,{action:true})
  assert.equal(g.voyage.freight,1)
  assert.equal(g.voyage.mineral,'copper')
  assert.equal(g.stars[0].yard.copper,0)
  assert.equal(g.stars[0].yard.ferrite,6)
  const copy=JSON.parse(JSON.stringify(g))
  for(let i=1;i<180;i++) passage(copy,p,{action:true})
  assert.equal(passage(copy,p,{}),'depart')
  assert.equal(copy.stars[0].stock,12)
  assert.equal(copy.stars[0].yard.copper,0)
  assert.equal(copy.voyage.freight,1)
})

test('cargo space scales with the hull, private warship guns save the drop',()=>{
  const g=ready()
  const order={id:'f2',freight:true}
  assert.equal(charter(g,4,p,2,order).freight,6)
  assert.ok(reserve(g,6,p,2,order))
  passage(g,p,{action:true})
  while(passage(g,p,{})!=='drop') assert.ok(g.clock<1000)
  const v=g.voyage
  assert.equal(v.mineral,'ferrite')
  assert.equal(g.stars[0].yard.ferrite,0)
  enter(g,v.port.address)
  deed(g,'visit',0)
  const abandoned=structuredClone(g)
  assert.ok(v.raiders.length)
  for(let i=0;i<24;i++) passage(g,p,{action:true,turn:v.raiders[0].side})
  assert.equal(v.repelled,1)
  for(let i=0;i<900;i++){
    if(passage(g,p,{action:true,turn:v.raiders[0]?.side})==='release') break
  }
  assert.equal(v.freight,6)
  assert.equal(v.lost,0)
  deed(g,'screen')
  assert.equal(g.stars[0].danger,0)
  assert.equal(g.stars[0].escort,3)
  for(let i=0;i<900;i++) if(passage(abandoned,p,{})==='release') break
  assert.ok(abandoned.voyage.freight<6)
})
