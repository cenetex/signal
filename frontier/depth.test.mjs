import test from 'node:test'
import assert from 'node:assert/strict'
import { depth } from './depth.mjs'

test('station and higher hull move on distinct planes without new allocations on pan',()=>{
  const old=globalThis.document
  const pass=()=>{}
  const transforms=[]
  const context=canvas=>new Proxy({
    canvas,save:pass,restore:pass,createRadialGradient:()=>({addColorStop:pass}),
    drawImage(image,...coords){
      assert.ok(image.width>0 && image.height>0 && coords.every(Number.isFinite))
    }
  },{get:(o,key)=>o[key]??pass})
  let count=0
  globalThis.document={createElement(){
    count++
    return {getContext(){return context(this)}}
  }}
  try{
    const c=context({})
    let stack=0
    c.translate=(x,y)=>transforms.push([x,y])
    c.save=()=>stack++
    c.restore=()=>stack--
    for(const level of [0,1,2,7]){
      const camera=Object.freeze({x:110,y:0,zoom:level ? .8 : 1.55,width:1280,height:720})
      transforms.length=0
      depth(c,camera,5,level,7)
      const before=count
      depth(c,{...camera,x:210},5,level,7)
      assert.equal(count,before)
      assert.equal(stack,0)
      const [[far],[near],[far2],[near2]]=transforms
      assert.ok(near-near2>far-far2 && far>far2)
      assert.ok(near-near2<100*camera.zoom)
      transforms.length=0
      depth(c,{...camera,x:100000},6,level,7)
      assert.deepEqual(transforms,[])
    }
  }finally{
    if(old===undefined) delete globalThis.document
    else globalThis.document=old
  }
})
