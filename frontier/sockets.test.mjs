import test from 'node:test'
import assert from 'node:assert/strict'
import { sockets } from './sockets.mjs'

const pod={x:0,y:0}
const cells=layout=>sockets(layout).map(({x,y})=>[x,y])

test('the bare pod offers six open faces, shared faces appear once',()=>{
  assert.deepEqual(cells([pod]),[[-1,-1],[0,-1],[-1,0],[1,0],[-1,1],[0,1]])
  assert.deepEqual(cells([pod,{x:1,y:0}]),[
    [-1,-1],[0,-1],[1,-1],[-1,0],[2,0],[-1,1],[0,1],[1,1]
  ])
})

test('offsets use the existing asymmetric hull bounds and turn clockwise on screen',()=>{
  const layout=[pod,{x:1,y:0},{x:1,y:-1}]
  const east=angle=>sockets(layout,angle).find(p=>p.x===2 && p.y===0)
  assert.deepEqual(east(0),{x:2,y:0,dx:1.25,dy:Math.sqrt(3)/4})
  const turned=east(Math.PI/2)
  assert.ok(Math.abs(turned.dx+Math.sqrt(3)/4)<1e-12)
  assert.ok(Math.abs(turned.dy-1.25)<1e-12)
  assert.deepEqual(sockets(layout),sockets([...layout].reverse()))
})

test('sockets respect the grid perimeter, empty layouts and enclosed holes',()=>{
  assert.deepEqual(cells([]),[])
  assert.deepEqual(cells([{x:-3,y:-2}]),[[-2,-2],[-3,-1]])
  const full=[]
  for(let y=-2;y<=2;y++) for(let x=-3;x<=3;x++) full.push({x,y})
  assert.deepEqual(cells(full),[])
  assert.deepEqual(cells(full.filter(p=>p.x||p.y)),[[0,0]])
})
