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
