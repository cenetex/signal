import test from 'node:test'
import assert from 'node:assert/strict'
import { universe, enter, scale } from './scales.mjs'
import { notebook, survey, market, exchange } from './intel.mjs'
import { deed } from './society.mjs'
import { reserve, forecast, WATCH } from './passage.mjs'
import { plot } from './chart.mjs'

test('a rumour is a lead, not a live feed or a shortcut',()=>{
  const g=universe(), p={credits:4}
  const chart=notebook(g,1)
  assert.deepEqual(chart.stars.filter(s=>s.known).map(s=>s.id),[0,4,5,6])
  assert.equal(chart.stars[6].danger,undefined)
  assert.equal(chart.stars[7].name,undefined)
  assert.deepEqual(plot(chart,7),[])
  assert.deepEqual(chart.stars[6].links,[0])
  exchange(g,p,1,'buy',4)
  assert.equal(p.credits,4)
  p.credits=5
  exchange(g,p,1,'buy',4)
  assert.equal(p.credits,0)
  assert.deepEqual(plot(notebook(g,1),7),[0,4,7])
  g.stars[4].danger=86
  assert.equal(notebook(g,1).stars[4].danger,0)
  exchange(g,p,1,'sell',4)
  assert.equal(p.credits,0)
  g.clock+=WATCH*4
  assert.equal(notebook(g,1).stars[4].stale,true)
  assert.equal(reserve(g,4,p),true)
  assert.equal(forecast(g,p,false).radio.quote.includes('86%'),false)
  assert.deepEqual(market(g,1),[])
})

test('factions buy a fresh copy once, even after reloading',()=>{
  const g=universe(), p={credits:0}
  survey(g,1)
  deed(g,'visit',4)
  notebook(g,1)
  g.clock+=WATCH
  exchange(g,p,1,'sell',0)
  assert.equal(p.credits,10)
  assert.equal(g.empires[1].science,2)
  const loaded=JSON.parse(JSON.stringify(g))
  assert.equal(notebook(loaded,1).stars[0].firsthand,true)
  exchange(loaded,p,1,'sell',0)
  deed(loaded,'visit',0)
  survey(loaded,1)
  deed(loaded,'visit',4)
  exchange(loaded,p,1,'sell',0)
  assert.equal(p.credits,10)
  loaded.clock+=6*WATCH
  assert.equal(market(loaded,1).some(o=>o.kind==='sell'),false)
  deed(loaded,'visit',0)
  survey(loaded,1)
  deed(loaded,'visit',4)
  exchange(loaded,p,1,'sell',0)
  assert.equal(p.credits,22)
})

test('nested crossings preserve parent surveys without exposing sibling sectors',()=>{
  const g=universe(), p={credits:5}
  notebook(g,1)
  exchange(g,p,1,'buy',4)
  survey(g,2)
  enter(g,scale(g,2).stars[4].address)
  survey(g,2)
  assert.equal(notebook(g,1).stars[4].known,1)
  assert.equal(notebook(g,2).stars[0].known,2)
  exchange(g,p,2,'sell',0)
  assert.equal(p.credits,12)
  enter(g,'')
  assert.equal(notebook(g,1).stars[4].known,2)
  assert.equal(notebook(g,3).stars[4].known,1)
})
