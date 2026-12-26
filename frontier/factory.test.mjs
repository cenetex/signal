import test from 'node:test'
import assert from 'node:assert/strict'
import { factoryStatus, factoryLine, stepFactory, feed, sortBatch, operation } from './factory.mjs'
import { inventory } from './yards.mjs'

const line=[
  {x:-2,y:0,kind:'hangar'},{x:-1,y:0,kind:'frame'},
  {x:0,y:0,kind:'refinery'},{x:0,y:1,kind:'cargo'},
  {x:1,y:1,kind:'workshop'},
  {x:-2,y:1,kind:'sorter'},{x:-2,y:2,kind:'sorter'},{x:-1,y:2,kind:'sorter'},
  {x:0,y:-1,kind:'reactor'}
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

test('each successive gate extracts its own mineral and rejects the rest',()=>{
  const raw=line.filter(p=>p.kind!=='sorter')
  const gates=line.filter(p=>p.kind==='sorter')
  for(let i=0;i<=3;i++){
    const s=star({})
    feed(s,'copper')
    const layout=raw.concat(gates.slice(0,i))
    const job=stepFactory(s,layout,0)
    assert.equal(job.filters.length,i)
    assert.deepEqual(job.recovered,[{},{ferrite:1},{ferrite:1,silica:1},{ferrite:1,silica:1,copper:4}][i])
    assert.equal(job.dumped.slag,2)
    assert.equal(job.dumped.copper,i===3?undefined:4)
    assert.equal(job.mix.length,8)
    assert.equal(operation(job,job.sortEnd-1),'Dumping tailings')
    assert.equal(s.yard.coil,0)
    stepFactory(s,layout,job.end)
    assert.equal(s.yard.coil,i===3?2:0)
    assert.equal(s.grit.ferrite,i?1:undefined)
    assert.equal(s.grit.silica,i>=2?1:undefined)
  }
  assert.match(factoryStatus(raw.concat(gates[1])),/sorters/)
  assert.deepEqual(factoryLine(raw.concat([...gates].reverse())).filters,[gates[0],gates[2],gates[1]])
})

test('a saved trace combines once with the next batch, never with past waste',()=>{
  const partial=line.filter(p=>p.x!==-1 || p.y!==2)
  let s=star({})
  for(const [i,layout] of [partial,line,line].entries()){
    feed(s,'ferrite')
    const job=stepFactory(s,layout,i*500)
    s=JSON.parse(JSON.stringify(s))
    assert.equal(stepFactory(s,layout,job.sortEnd),undefined)
    const press=stepFactory(s,layout,job.end)
    stepFactory(s,layout,press.end)
    assert.equal(s.yard.wafer,i>=1?1:0)
    assert.equal(s.yard.coil,i===2?1:0)
    assert.equal(s.yard.frame,i+1)
  }
})

test('all grains accounted for across variable seams and partial banks',()=>{
  const filters=factoryLine(line).filters
  let grit={}
  for(const ore of ['silica','ferrite','copper']) for(let n=0;n<=3;n++){
    const batch=sortBatch(ore,filters.slice(0,n),grit)
    const sum=obj=>Object.values(obj).reduce((a,b)=>a+b,0)
    assert.equal(sum(grit)+8,2*sum(batch.outputs)+sum(batch.rest)+sum(batch.dumped))
    grit=batch.rest
  }
})
