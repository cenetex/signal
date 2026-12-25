import test from 'node:test'
import assert from 'node:assert/strict'
import { assembly, drawAssembly } from './assembly.mjs'
import { armada } from './armada.mjs'
import { convoy } from './leviathan.mjs'
import { capital, dockHull } from './capital.mjs'

test('capital flight paints one adjacent bay and reuses station tiles across a moving view',()=>{
  let canvases=0, depth=0, plated=0, open=0, pulses=0
  const noop=()=>{}
  const context=canvas=>new Proxy({
    canvas,globalAlpha:1,
    save(){depth++},restore(){depth--},
    createRadialGradient(){return {addColorStop:noop}},
    arc(x,y,r,start){
      if(!canvas.width && r===29 && start===0) open++
      if(!canvas.width && r>=33 && r<=63) pulses++
    },
    drawImage(image,...args){
      assert.ok(image.width && image.height)
      assert.ok(args.every(Number.isFinite))
      if(args.length===8){
        assert.ok(args[6]>0 && args[6]<=850)
        plated=args[2]/image.width
      }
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
      assert.equal(open,1+2*level)
      assert.equal(depth,0)
    }
    for(const level of [1,2,4]){
      const cradle={...hull,level,building:true,progress:0}
      const rings=open
      plated=0
      dockHull(c,cradle,0)
      assert.equal(plated,0)
      const warm=canvases
      for(const progress of [.125,.25,.5,.875,1]){
        dockHull(c,{...cradle,progress},progress*10)
        assert.equal(plated,progress)
      }
      assert.equal(open,rings)
      dockHull(c,{...cradle,building:false},12)
      assert.equal(open,rings+1)
      assert.equal(canvases,warm)
      assert.equal(depth,0)
    }
    capital(c,camera,1,field) // Warm the level-three hull after changing bays.
    const layout=['bridge','drive','hangar','frame','refinery','mining','battery','cargo','drive+']
      .map((kind,i)=>({kind,x:i%3-1,y:Math.floor(i/3)-1}))
    const ship=field.ship
    Object.assign(ship,{layout,phase:'warp',raiders:[],patrol:3})
    const before=structuredClone(ship)
    const plan=assembly(layout,ship.color)
    assert.equal(plan.drives.length,2)
    assert.equal(plan.decks.length,1)
    for(let n=0;n<2;n++){
      const warm=canvases
      drawAssembly(c,layout,124,ship.color)
      capital(c,camera,n,field)
      dockHull(c,ship,n)
      armada(c,ship,n)
      convoy(c,{...ship,level:1},n)
      if(n) assert.equal(canvases,warm)
      assert.equal(depth,0)
    }
    assert.deepEqual(ship,before)
    assert.equal(assembly(structuredClone(layout),ship.color),plan)
    const warm=canvases
    const changed=assembly([...layout,{kind:'frame',x:-2,y:0}],ship.color)
    assert.ok(changed.w>plan.w)
    assert.equal(canvases,warm+1) // no new voxel stamps
    camera.station=['hub','drill','slipway','workshop','frame']
      .map((kind,i)=>({kind,x:i%3,y:Math.floor(i/3)}))
    capital(c,camera,1,field)
    const station=assembly(camera.station,'#85ffe0')
    assert.deepEqual(station.hub,{kind:'hub',x:-24,y:-6*Math.sqrt(3)})
    const petals=[[0,0],[-1,0],[1,0],[-1,-1],[0,-1],[-1,1],[0,1]]
      .map(([x,y],i)=>({x,y,kind:i?'frame':'hub'}))
    const hex=assembly(petals)
    assert.equal(hex.links.length,12)
    assert.equal(hex.links.filter(p=>Math.abs(Math.hypot(p.x,p.y)-12)<1e-6).length,6)
    assert.equal(hex.w,72)
    const long=assembly(Array.from({length:15},(_,x)=>({x,y:0,kind:'frame'})))
    assert.equal(long.image.width,long.w*4)
    const docked=canvases
    capital(c,camera,2,field)
    assert.equal(canvases,docked)
    const beacons=pulses
    capital(c,camera,1,{...field,ports:[],parent:null,rocks:[],
      traffic:[{kind:'hauler',disabled:true,x:0,y:0,angle:0,r:26}]})
    assert.equal(pulses,beacons+2)
  }finally{
    if(old===undefined) delete globalThis.document
    else globalThis.document=old
  }
})
