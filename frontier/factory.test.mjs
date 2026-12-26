import test from 'node:test'
import assert from 'node:assert/strict'
import { factoryStatus, stepFactory } from './factory.mjs'
import { inventory } from './yards.mjs'

const line=[
  {x:-2,y:0,kind:'hangar'},{x:-1,y:0,kind:'frame'},
  {x:0,y:0,kind:'refinery'},{x:0,y:1,kind:'cargo'},
  {x:1,y:1,kind:'workshop'},{x:0,y:-1,kind:'reactor'}
]
function star(stock){
  const s={}
  Object.assign(inventory(null,s),stock)
  return s
}

test('a complete powered path is needed, including across offset rows',()=>{
  assert.equal(factoryStatus(line),'')
  assert.equal(factoryStatus(line.map(p=>p.kind==='hangar'?{...p,kind:'hub'}:p)),'')
  const s=star({ferrite:2,plate:2})
  const before=structuredClone(s)
  for(const kind of ['reactor','hangar','workshop','refinery','frame','cargo']){
    const broken=line.filter(p=>p.kind!==kind)
    assert.ok(factoryStatus(broken))
    assert.equal(stepFactory(s,broken,100),undefined)
    assert.deepEqual(s,before)
  }
  // A powered drive can pass current, but can't convey ore.
  assert.match(factoryStatus(line.map(p=>p.kind==='frame'?{...p,kind:'drive'}:p)),/dock/)
  assert.match(factoryStatus([...line.slice(0,-1),{x:3,y:-2,kind:'reactor'}]),/reactor/)
})

test('smelting and pressing debit once each through reload and repeated ticks',()=>{
  let s=star({ferrite:1,motor:3})
  const melt=stepFactory(s,line,13)
  assert.equal(melt.kind,'plate')
  assert.deepEqual(melt.path,[{x:-2,y:0},{x:-1,y:0},{x:0,y:0}])
  assert.equal(s.yard.ferrite,0)
  assert.equal(s.yard.plate,0)
  s=JSON.parse(JSON.stringify(s))
  for(let t=13;t<melt.end;t++) assert.equal(stepFactory(s,line,t),undefined)
  const press=stepFactory(s,line,melt.end)
  assert.equal(press.kind,'frame')
  assert.deepEqual(press.from,melt.to)
  assert.deepEqual(press.path,[{x:0,y:0},{x:0,y:1},{x:1,y:1}])
  assert.equal(s.yard.frame,0)
  assert.equal(stepFactory(s,line,press.end),undefined)
  assert.deepEqual([s.yard.plate,s.yard.frame,s.yard.motor,s.produced.frame],[0,1,3,1])
})

test('full bins and active orders protect stock while open lines continue',()=>{
  const s=star({ferrite:1,plate:23,frame:24,copper:1,silica:1,wafer:23})
  const before=structuredClone(s.yard)
  s.yard.job={kind:'carrier'}
  assert.equal(stepFactory(s,line,0),undefined)
  s.yard.job=null
  assert.deepEqual(s.yard,before)
  const coils=stepFactory(s,line,1)
  assert.equal(coils.kind,'coil')
  assert.equal(stepFactory(s,line,100),undefined)
  assert.deepEqual(s.yard,{...before,copper:0})
  assert.equal(stepFactory(s,line,coils.end),undefined)
  assert.deepEqual(s.yard,{...before,copper:0,coil:2})
  s.yard.wafer--
  const cut=stepFactory(s,line,coils.end+1)
  assert.equal(cut.kind,'wafer')
  assert.equal(s.yard.wafer,22)
  stepFactory(s,line,cut.end)
  assert.equal(s.yard.wafer,24)
  assert.equal(s.yard.silica,0)
})

test('a blocked exit holds the batch through a reload without extra output',()=>{
  let s=star({copper:1})
  const batch=stepFactory(s,line,0)
  s.yard.coil=23
  stepFactory(s,line,batch.end)
  assert.equal(s.yard.coil,23)
  assert.equal(s.flow.input,'copper')
  s=JSON.parse(JSON.stringify(s))
  s.yard.coil--
  stepFactory(s,line,batch.end+10)
  stepFactory(s,line,batch.end+10)
  assert.equal(s.flow,undefined)
  assert.equal(s.yard.coil,24)
  assert.equal(s.yard.copper,0)
})

test('a pre-machine animation never credits a second output',()=>{
  const s=star({coil:2})
  s.flow={start:1,end:51,kind:'coil'}
  stepFactory(s,line,51)
  assert.equal(s.yard.coil,2)
  assert.equal(s.flow,undefined)
})
