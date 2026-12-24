import test from 'node:test'
import assert from 'node:assert/strict'
import { plan } from './rivals.mjs'

// A short lane from the interior shipyard through the frontier colony.
// Record orders without granting any direct write access to the simulation.
function border(i,turn,status='peace') {
  const stars = [i,i,0].map((owner,id)=>({
    id,owner,ships:[8,10,2][id],links:[[1],[0,2],[1]][id],pop:2,buildings:[]
  }))
  const empires = [0,1,2,3].map(id=>({id,metal:50,credits:30,tech:[],known:[2,2,2]}))
  const relations = empires.map(()=>empires.map(()=>({status,until:0,trust:50})))
  // Only these two empires are fighting.
  for (const id of [1,2,3]) relations[i][id].status='peace'
  const g = {turn,empires,relations,stars,fleets:[]}
  function orders() {
    const before=structuredClone(g), log=[]
    plan(g,i,cmd=>{log.push(cmd);return 'rejected'},()=>0.25)
    assert.deepEqual(g,before)
    return log
  }
  return {g,orders}
}

test('rivals choose different research, and raiders respect an opening truce',()=>{
  for (const [i,first] of [[1,'drills'],[2,'optics'],[3,'armor']]) {
    const {g,orders}=border(i,10)
    const opening=orders()
    assert.equal(opening[0].key,first)
    assert.ok(!opening.some(c=>c.type==='war'))
    if (i===2) assert.ok(opening.some(c=>c.type==='trade'))
    if (i===3) {
      g.turn=11
      assert.ok(orders().some(c=>c.type==='war' && c.id===0))
      g.relations[i][0].until=15
      assert.ok(!orders().some(c=>c.type==='war'))
    }
  }
})

test('an invasion needs a survey and enough power to beat the local garrison',()=>{
  const {g,orders}=border(3,18,'war')
  const attacks=()=>orders().filter(c=>c.type==='send' && c.to===2)
  assert.deepEqual(attacks(),[{type:'send',id:1,to:2,ships:7}])
  g.stars[2].ships=5
  g.stars[2].buildings=['fort']
  assert.deepEqual(attacks(),[])
  assert.ok(orders().some(c=>c.type==='send' && c.id===0 && c.to===1))
  g.empires[3].tech=['lasers','carriers']
  assert.equal(attacks().length,1)
  g.empires[3].known[2]=1
  assert.deepEqual(attacks(),[])
  assert.ok(orders().some(c=>c.type==='survey' && c.id===2))
})

test('a threat to the frontier keeps its defenders in place',()=>{
  const {g,orders}=border(3,18,'war')
  g.fleets.push({from:2,to:1,owner:0,ships:12})
  const moves=orders().filter(c=>c.type==='send')
  assert.deepEqual(moves,[{type:'send',id:0,to:1,ships:7}])
})

test('the next charter takes priority over discretionary spending',()=>{
  const {g,orders}=border(1,8)
  const e=g.empires[1]
  Object.assign(g.stars[2],{owner:-1,ore:2,food:1,science:1})
  Object.assign(e,{ready:9,metal:20,credits:12})
  assert.ok(!orders().some(c=>c.type==='colonize' || c.type==='build'))
  g.turn=9
  assert.ok(orders().some(c=>c.type==='colonize' && c.id===2))
})
