import test from 'node:test'
import assert from 'node:assert/strict'
import { assembly } from './assembly.mjs'
import { paint } from './paint.mjs'

test('tug and captain see a single rig, live freight, and a chain to the anchor rock',()=>{
  const noop=()=>{}, images=[], loads=[], chains=[]
  let depth=0, last, canvases=0
  const context=canvas=>new Proxy({
    canvas,globalAlpha:1,
    save(){depth++},restore(){depth--},
    createImageData(w,h){return {data:new Uint8ClampedArray(w*h*4)}},
    createRadialGradient(){return {addColorStop:noop}},
    translate(x,y){last=[x,y]},
    drawImage(image){if(!canvas) images.push(image)},
    fillRect(x,y,w,h){
      if(canvas) return
      if(this.fillStyle==='#ffe080') loads.push(last)
      if(this.fillStyle==='#b1c4cf' && h===2) chains.push(last)
    }
  },{get:(o,k)=>o[k]??noop})
  const old=globalThis.document
  globalThis.document={createElement(){canvases++;return {getContext(){return context(this)}}}}
  try{
    const c=context(null)
    const layout=['anchor','hub','frame','refinery','reactor'].map((kind,i)=>({kind,x:i-1,y:0}))
    const dock={x:0,y:0,level:1,rig:true,layout,color:'#89ffe5',anchored:true}
    const player={id:'pilot',x:192,y:0,r:13,angle:0,layout:[{kind:'bridge',x:0,y:0}],thrust:true}
    const world={npcs:[],players:[player],events:[],rocks:[],stations:[{x:0,y:0,r:60,online:true}]}
    const camera={width:1280,height:720,x:0,y:0,zoom:1,dock,station:layout,clock:10,
      flow:{kind:'plate',path:layout.slice(1,4),start:0,end:40}}
    const rig=assembly(layout,dock.color)
    const tug=assembly(player.layout,'#ffb45f')
    paint(c,world,player,camera,0)
    assert.equal(images.filter(i=>i===rig.image).length,1)
    assert.equal(images.at(-1),tug.image)
    assert.deepEqual(loads,[[-12,0]])
    images.length=0
    const rock={id:'a',x:-220,y:0,r:75}
    camera.field={ship:dock,level:1,seed:6,ports:[],traffic:[],rocks:[rock],anchorRock:{...rock}}
    camera.clock=30
    paint(c,world,player,camera,1)
    assert.deepEqual(loads,[[-12,0],[12,0]])
    assert.deepEqual(chains,[[-80,0]])
    assert.equal(images.filter(i=>i===rig.image).length,1)
    const warm=canvases
    camera.clock=40
    dock.anchored=false
    paint(c,world,player,camera,2)
    assert.equal(canvases,warm)
    assert.equal(chains.length,1)
    assert.equal(loads.length,2)
    assert.equal(depth,0)
  }finally{
    if(old===undefined) delete globalThis.document
    else globalThis.document=old
  }
})
