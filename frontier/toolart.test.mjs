import test from 'node:test'
import assert from 'node:assert/strict'
import { toolOrigin } from './assembly.mjs'

test('beam origins follow the centred, rotated tug after each snap', t=>{
  const old=globalThis.document
  const noop=()=>{}
  globalThis.document={createElement(){
    return {getContext(){return new Proxy({canvas:this},{get:(o,k)=>o[k]??noop})}}
  }}
  t.after(()=>{
    if(old===undefined) delete globalThis.document
    else globalThis.document=old
  })
  const ship={x:120,y:30,r:13,angle:Math.PI/2}
  assert.equal(toolOrigin(ship,'laser'),ship)
  ship.layout=[{kind:'bridge',x:0,y:0},{kind:'laser',x:1,y:0}]
  assert.deepEqual(toolOrigin(ship,'laser'),{x:120,y:30+29/4})
  assert.equal(toolOrigin(ship,'tractor'),ship)
  ship.layout=[...ship.layout,{kind:'tractor',x:-1,y:0}]
  ship.r=26
  assert.ok(Math.abs(toolOrigin(ship,'laser').y-(30+58/3))<1e-9)
  assert.ok(Math.abs(toolOrigin(ship,'tractor').y-(30-58/3))<1e-9)
})
