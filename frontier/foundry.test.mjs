import test from 'node:test'
import assert from 'node:assert/strict'
import { drawFoundry } from './foundry.mjs'
import { stamp } from './assembly.mjs'

test('both lines share cached machines and carry their own tool into the cradle', t=>{
  const old=globalThis.document
  const labels=[], deliveries=[], noop=()=>{}
  let depth=0, sheets=0, position
  function context(canvas){
    return new Proxy({
      canvas,
      save(){depth++},restore(){depth--},
      createRadialGradient(){return {addColorStop:noop}},
      translate(x,y){position=[x,y]},
      fillText(text){labels.push(text)},
      drawImage(image,x,y,w){if(!canvas && w===20) deliveries.push({image,position})}
    },{get:(o,key)=>o[key]??noop})
  }
  globalThis.document={createElement(){
    sheets++
    return {getContext(){return context(this)}}
  }}
  t.after(()=>{
    if(old===undefined) delete globalThis.document
    else globalThis.document=old
  })
  const c=context(null)
  const lines=['laser','tractor'].map(kind=>({kind,active:false,progress:1,stock:1}))
  drawFoundry(c,0,lines)
  assert.deepEqual(labels,['LASER ×1','TRACTOR ×1'])
  const warm=sheets
  for(const seconds of [1,2,3,4,4.5,5,5.5]){
    const orders=lines.map(({kind})=>({kind,active:true,progress:seconds/6,stock:0}))
    drawFoundry(c,seconds,orders)
  }
  assert.deepEqual(labels.slice(-2),['LASER ×0','TRACTOR ×0'])
  assert.equal(deliveries.length,4)
  for(const [i,{kind}] of lines.entries()){
    assert.equal(deliveries[i].image,stamp(kind))
    assert.deepEqual(deliveries[i].position,[111,-76])
    assert.deepEqual(deliveries[i+2].position,[69.5,-53.5])
  }
  assert.equal(sheets,warm)
  assert.equal(depth,0)
})
