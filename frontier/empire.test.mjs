import assert from 'node:assert/strict'
import test from 'node:test'
import { campaign, command, flightReward, flightTime, income, standings, yieldAt } from './empire.mjs'

const reload = g => JSON.parse(JSON.stringify(g))
const order = (g,type,id,key) => assert.equal(command(g,{type,id,key}),null)
function turns(g,n) {
  for (let i=0;i<n;i++) order(g,'end')
}

test('a saved campaign reproduces rival decisions and economic history',()=>{
  const g=campaign(43)
  assert.deepEqual(g,campaign(43))
  assert.notDeepEqual(g.stars,campaign(44).stars)
  turns(g,7)
  const copy=reload(g)
  turns(g,10)
  turns(copy,10)
  assert.deepEqual(copy,g)
  for (const r of standings(g).slice(1)) assert.ok(r.worlds>1)
})

test('survey opens the next frontier, but a charter needs a border and a three-turn cooldown',()=>{
  const g=campaign(), e=g.empires[0]
  const [a,b]=g.stars[0].links
  const outer=g.stars[a].links.find(id=>!e.known[id])
  assert.equal(g.stars[outer].known,0)
  assert.ok(command(g,{type:'survey',id:outer}))
  assert.ok(command(g,{type:'colonize',id:a}))
  order(g,'survey',a)
  assert.equal(g.stars[a].known,2)
  assert.equal(g.stars[outer].known,1)
  assert.equal(e.credits,35)
  order(g,'survey',outer)
  assert.equal(e.credits,20)
  assert.ok(command(g,{type:'colonize',id:outer}))
  order(g,'colonize',a)
  assert.equal(e.credits,8)
  assert.equal(e.metal,20)
  order(g,'survey',b)
  turns(g,2)
  const saved=reload(g)
  assert.match(command(g,{type:'colonize',id:b}),/turn 4/)
  assert.deepEqual(g,saved)
  turns(g,1)
  order(g,'colonize',b)
  assert.equal(g.stars[b].owner,0)
})

test('research requires prerequisites, charges once and improves actual yields',()=>{
  const g=campaign(), e=g.empires[0], home=g.stars[0]
  assert.ok(command(g,{type:'research',key:'drills'}))
  e.science=68
  assert.ok(command(g,{type:'research',key:'fusion'}))
  home.buildings.push('mine')
  const before=yieldAt(home,e)
  order(g,'research',0,'drills')
  assert.ok(command(g,{type:'research',key:'drills'}))
  order(g,'research',0,'fusion')
  assert.equal(e.science,0)
  assert.equal(yieldAt(home,e).metal,before.metal+2)
  assert.equal(yieldAt(home,e).credits,before.credits+2)
  order(g,'focus',0,'science')
  assert.equal(yieldAt(home,e).science,before.science+2)
  assert.equal(yieldAt(home,e).growth,before.growth-2)
})

test('construction refunds only three quarters and governors reserve a charter',()=>{
  const g=campaign(), e=g.empires[0], home=g.stars[0]
  order(g,'build',0,'lab')
  assert.equal(e.metal,22)
  assert.ok(command(g,{type:'build',id:0,key:'ship'}))
  order(g,'cancel',0)
  assert.equal(e.metal,34)
  e.metal=31
  order(g,'govern',0,'develop')
  turns(g,1)
  assert.equal(home.queue,null)
  turns(g,1)
  assert.deepEqual(home.queue,{key:'mine',left:2})
  order(g,'govern',0,'defend')
  turns(g,2)
  assert.deepEqual(home.buildings,['mine'])
  turns(g,1)
  assert.equal(home.queue.key,'fort')
})

test('gifts transfer reserves once per turn, treaties benefit both signatories after reload',()=>{
  const g=reload(campaign())
  const before=income(g,0)
  order(g,'gift',1)
  assert.equal(g.empires[0].credits,20)
  assert.equal(g.empires[1].credits,60)
  assert.ok(command(g,{type:'gift',id:1}))
  assert.ok(command(g,{type:'alliance',id:1}))
  order(g,'trade',1)
  assert.equal(income(g,0).credits,before.credits+5)
  turns(g,9)
  order(g,'alliance',1)
  assert.equal(g.relations[1][0].status,'alliance')
  assert.deepEqual(g.relations[0][1],g.relations[1][0])
  assert.equal(income(g,0).science,yieldAt(g.stars[0],g.empires[0]).science+3)
})

// Put a small Meridian outpost on a two-turn lane, isolated from reinforcements.
function border() {
  const g=campaign(), home=g.stars[0]
  const id=home.links.find(j=>flightTime(home,g.stars[j],g.empires[0])===2)
  order(g,'survey',id)
  order(g,'colonize',id)
  g.stars[id].owner=1
  g.empires[1].metal=0
  return {g,target:g.stars[id],wave:{type:'send',id:0,to:id,ships:2}}
}

test('a siege requires war, leaves a guard and combines same-turn arrivals',()=>{
  const {g,target,wave}=border()
  assert.ok(command(g,wave))
  assert.ok(command(g,{type:'war',id:1}))
  g.turn=10
  order(g,'war',1)
  assert.ok(command(g,{...wave,ships:8}))
  assert.ok(command(g,{type:'peace',id:1}))
  assert.equal(command(g,wave),null)
  assert.equal(command(g,wave),null)
  assert.equal(standings(g)[0].ships,8)
  turns(g,1)
  assert.equal(target.owner,1)
  assert.equal(g.fleets[0].eta,1)
  turns(g,1)
  assert.equal(target.owner,0)
  assert.equal(target.ships,2)
  assert.equal(target.queue,null)
})

test('a bastion holds against an otherwise lethal siege',()=>{
  const {g,target,wave}=border()
  target.buildings.push('fort')
  g.turn=10
  order(g,'war',1)
  assert.equal(command(g,{...wave,ships:4}),null)
  turns(g,2)
  assert.equal(target.owner,1)
  assert.equal(target.ships,1)
  assert.equal(g.stars[0].ships,4)
})

test('peace redirects a fleet already in transit and creates a fresh truce',()=>{
  const {g,target,wave}=border()
  g.turn=10
  order(g,'war',1)
  g.turn=15
  assert.equal(command(g,wave),null)
  order(g,'peace',1)
  assert.ok(command(g,{type:'war',id:1}))
  turns(g,2)
  assert.equal(target.owner,1)
  assert.equal(g.stars[0].ships,8)
  assert.equal(g.fleets.filter(f=>f.owner===0).length,0)
})

test('only the pilot earns a cargo bonus, once per strategic turn across saves',()=>{
  const g=campaign(), e=g.empires[0]
  const delivery={type:'sell',playerId:'local'}
  assert.equal(flightReward(g,{...delivery,playerId:'npc1'}),'')
  assert.ok(flightReward(g,delivery))
  assert.deepEqual([e.metal,e.credits,e.science],[48,44,14])
  const copy=reload(g)
  assert.equal(flightReward(copy,{...delivery,type:'trade'}),'')
  assert.deepEqual(copy,g)
  turns(copy,1)
  assert.ok(flightReward(copy,delivery))
})

// Start one decision from a victory threshold without playing a scripted opening.
function claim(g,sites) {
  for(const s of sites) Object.assign(s,{owner:0,pop:1,growth:0,ships:5,focus:'balanced',known:2})
}

test('a relic can only be decoded once, four sites must broadcast for three turns',()=>{
  const g=campaign(), ruins=g.stars.filter(s=>s.relic).slice(0,4)
  claim(g,ruins)
  order(g,'recover',ruins[0].id,'study')
  assert.equal(g.empires[0].science,42)
  assert.ok(command(g,{type:'recover',id:ruins[0].id,key:'salvage'}))
  g.empires[0].tech.push('optics','archives','ascension')
  turns(g,2)
  assert.equal(g.outcome,null)
  turns(g,1)
  assert.deepEqual(g.outcome,{reason:'Final signal',winner:0,turn:4})
  assert.ok(command(g,{type:'end'}))
  assert.equal(g.turn,4)
})

test('territory, diplomacy, elimination and the turn limit resolve distinct endings',()=>{
  const dominion=campaign()
  claim(dominion,dominion.stars.slice(4,19))
  order(dominion,'end')
  assert.equal(dominion.outcome.reason,'Galactic dominion')
  const council=campaign()
  claim(council,council.stars.slice(4,11))
  for(const id of [1,2,3]) {
    order(council,'trade',id)
    council.relations[0][id].trust=70
    order(council,'alliance',id)
  }
  assert.equal(council.outcome.reason,'United charter')
  const last=campaign()
  claim(last,last.stars.slice(1,4))
  order(last,'end')
  assert.equal(last.outcome.reason,'Last empire')
  const lost=campaign()
  lost.stars[0].owner=1
  order(lost,'end')
  assert.equal(lost.outcome.reason,'Last colony lost')
  const timeout=campaign()
  timeout.turn=99
  order(timeout,'end')
  assert.equal(timeout.outcome.reason,'Centennial score')
  assert.equal(timeout.outcome.winner,standings(timeout).sort((a,b)=>b.score-a.score)[0].id)
})

test('exchange respects both budgets and charges a spread',()=>{
  const g=campaign(), e=g.empires[0]
  order(g,'buy')
  assert.deepEqual([e.metal,e.credits],[48,10])
  assert.ok(command(g,{type:'buy'}))
  for(let n=0;n<4;n++) order(g,'sell')
  assert.ok(command(g,{type:'sell'}))
  assert.deepEqual([e.metal,e.credits],[8,70])
})

test('briefing covers rival orders and completed works without repeating old dispatches',()=>{
  const g=campaign()
  order(g,'survey',1) // Watch the approaches to Meridian.
  order(g,'build',0,'farm')
  turns(g,1)
  assert.ok(g.briefing.some(r=>r.text.includes('Meridian Combine settled')))
  assert.ok(!g.briefing.some(r=>r.text.includes('first three')))
  turns(g,1)
  assert.ok(g.briefing.some(r=>r.star===0 && r.text.includes('Hydroponics')))
  turns(g,1)
  assert.ok(!g.briefing.some(r=>r.text.includes('Hydroponics')))
})
