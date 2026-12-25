import test from 'node:test'
import assert from 'node:assert/strict'
import { capital, dockHull } from './capital.mjs'

test('capital flight paints one adjacent bay and reuses station tiles across a moving view',()=>{
  let canvases=0, depth=0, bays=0
  const noop=()=>{}
  const context=canvas=>new Proxy({
    canvas,globalAlpha:1,
    save(){depth++},restore(){depth--},
    createRadialGradient(){return {addColorStop:noop}},
    drawImage(image,...args){
      assert.ok(image.width && image.height)
      assert.ok(args.every(Number.isFinite))
      if(args[2]===850) bays++
    }
  },{get:(obj,key)=>obj[key]??noop})
  const old=globalThis.document
  globalThis.document={createElement(){canvases++;return {getContext(){return context(this)}}}}
  try{
    const c=context({}), camera={width:1280,height:720,x:0,y:0,zoom:.75}
    const field={tick:40,seed:9,cargo:3,refined:true,shot:{x:80,y:77,life:3},
      rocks:[{x:321,y:-130,r:60,hit:8}],
      ports:['station','mine','refinery'].map((kind,i)=>({kind,x:i*320-400,y:200,r:180,ready:90})),
      traffic:['escort','raider','hauler'].map((kind,i)=>({kind,x:10,y:i*45,angle:2,r:20,hp:30}))}
    const hull={x:0,y:0,capacity:48,color:'#acdbdc',flag:4,loaded:43,angle:.42}
    dockHull(c,{...hull,level:1},0)
    for(const level of [1,2,3]){
      field.level=level
      field.ship={...hull,level,boost:true,thrust:true}
      field.parent={...hull,level:level+1,x:575}
      const before=structuredClone(field)
      capital(c,camera,0,field)
      assert.deepEqual(field,before)
      const warm=canvases
      camera.x+=45
      field.ship.boost=false
      field.ship.braking=true
      capital(c,camera,1,field)
      field.parent.level++
      capital(c,camera,2,field)
      assert.equal(canvases,warm)
      assert.equal(bays,1+2*level)
      assert.equal(depth,0)
    }
  }finally{
    if(old===undefined) delete globalThis.document
    else globalThis.document=old
  }
})
