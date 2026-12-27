import test from 'node:test'
import assert from 'node:assert/strict'
import { universe } from './scales.mjs'
import { network, foundation, district } from './ports.mjs'

test('only working routes that touch this network support deeper construction',()=>{
  const g=universe()
  assert.equal(foundation(g,2),'')
  assert.match(foundation(g,3),/survey/)
  g.routes=[{from:4,to:5,active:true,delivered:1},{from:0,to:4,active:true,delivered:0,status:'Under way'}]
  assert.equal(network(g).length,1)
  assert.match(foundation(g,3),/Under way/)
  g.routes[1].delivered++
  assert.equal(foundation(g,4),'')
  assert.match(foundation(g,5),/command/)
  g.leader=true
  assert.equal(foundation(g,5),'')
  g.routes[0].active=false
  assert.match(foundation(g,5),/third/)
  g.stars[4].pop=0
  assert.equal(network(g).length,1)
})
test('port history drives the appearance of a sector',()=>{
  const g=universe(),s=g.stars[0]
  for(const [patch,kind] of [[{development:3},'industrial'],[{owner:1},'occupied'],
    [{pop:0},'ruin'],[{pop:2,owner:0,development:0,specialty:'Hydroponics'},'frontier'],[{goblins:3},'dragon']]){
    Object.assign(s,patch)
    assert.equal(district(g).kind,kind)
  }
})
