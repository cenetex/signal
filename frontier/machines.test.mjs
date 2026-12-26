import test from 'node:test'
import assert from 'node:assert/strict'
import { drawMachines } from './machines.mjs'
import { hexPoint } from './hex.mjs'

const layout=[
  {x:0,y:0,kind:'hangar'}, {x:1,y:0,kind:'cargo'},
  {x:1,y:1,kind:'refinery'}, {x:2,y:1,kind:'workshop'}
]
const plan={cells:layout.map(({x,y,kind})=>{
  const p=hexPoint(x,y)
  return {x:p.x*24,y:p.y*24,kind}
})}
const line={intake:layout.slice(0,3),press:layout.slice(2)}
const flow={input:'silica',kind:'wafer',path:line.intake,source:{x:-41,y:18,id:'ore1',r:7,angle:.7},
  start:0,grabEnd:30,crushEnd:50,feedEnd:80,heatEnd:110,end:130}

function render(clock,job=flow,deck=plan){
  const colors=[],transforms=[]
  let depth=0, rocks=0
  const c={
    save(){depth++},restore(){depth--},
    rotate(a){assert.ok(Number.isFinite(a))},
    translate(x,y){assert.ok(Number.isFinite(x+y));transforms.push([x,y])},
    fillRect(...args){assert.ok(args.every(Number.isFinite));colors.push(this.fillStyle)},
    drawImage(){rocks++}
  }
  drawMachines(c,deck,layout,{line,flow:job,clock})
  assert.equal(depth,0)
  return {colors,transforms,rocks}
}

test('the claw closes at the actual tow position, then feeds the rollers and furnace',t=>{
  const before=globalThis.document
  globalThis.document={createElement(){
    return {getContext(){return new Proxy({canvas:this},{get:(o,k)=>o[k]??(()=>{})})}}
  }}
  t.after(()=>{if(before) globalThis.document=before; else delete globalThis.document})
  const first=render(0)
  assert.ok(first.transforms.some(([x,y])=>x===-41 && y===18))
  assert.equal(first.rocks,1)
  assert.equal(render(40).rocks,1)
  assert.equal(render(67).rocks,0)
  assert.ok(render(67).colors.includes('#6adfff'))
  assert.ok(render(91).colors.includes('#ff6329'))
  assert.equal(render(123).colors.filter(c=>c==='#6adfff').length,2)
  assert.deepEqual(render(flow.end),render(-1))
  assert.equal(render(1,{...flow,source:undefined}).rocks,1)
})

test('ingots reach the press and an old or detached path cannot animate',()=>{
  const job={input:'plate',kind:'frame',path:line.press,start:0,feedEnd:22,end:40}
  assert.ok(render(33,job).colors.includes('#fff9c5'))
  assert.deepEqual(render(3,{...job,input:undefined}),render(-1))
  assert.equal(render(3,job,{cells:[]}).colors.length,0)
})

test('three screens peel off iron, silica and copper while waste clears the hull',()=>{
  const filters=[-1,0,1].map(x=>({x,y:-1,kind:'sorter'}))
  const tiles=[...layout,...filters]
  const deck={cells:tiles.map(({x,y,kind})=>{
    const point=hexPoint(x,y)
    return {x:point.x*24,y:point.y*24,kind}
  })}
  const mix=['ferrite','silica','ferrite','slag','ferrite','copper','ferrite','slag']
  const batch={...flow,filters,mix,outputs:{plate:2,coil:1},rest:{silica:1},sortEnd:154,feedEnd:190,heatEnd:220,end:240}
  function sample(clock,job=batch){
    const chips=[]
    const c={
      save(){},restore(){},translate(){},rotate(){},
      fillRect(x,y,w,h){
        assert.ok(Number.isFinite(x+y+w+h))
        if(w<=2.8 && w===h) chips.push({x:x+w/2,y:y+h/2,tone:this.fillStyle})
      }
    }
    drawMachines(c,deck,tiles,{clock,flow:job,line:{...line,filters:job.filters}})
    return chips
  }
  const first=sample(75)
  assert.ok(first.some(p=>p.tone==='#ff7b64'))
  assert.ok(first.some(p=>p.tone==='#6adfff'))
  assert.ok(first.some(p=>p.tone==='#ffbc47'))
  const final=sample(149)
  assert.ok(final.some(p=>p.tone==='#837b91' && p.y< -24))
  assert.ok(!final.some(p=>p.tone==='#ffbc47' && p.y< -30))
  const rack=sample(171)
  assert.ok(rack.some(p=>p.tone==='#6adfff' && p.x===-5 && p.y===6.5))
  assert.ok(rack.some(p=>p.tone==='#ffbc47' && p.x>0))
  const ironOnly=sample(95,{...batch,filters:filters.slice(0,1),sortEnd:102})
  assert.ok(ironOnly.some(p=>p.tone==='#ffbc47' && p.y< -24))
  const bypass=sample(71,{...batch,filters:[],sortEnd:76,feedEnd:76,heatEnd:76,end:76,outputs:{}})
  assert.ok(bypass.some(p=>p.tone==='#ff7b64' && p.x>15))
})
