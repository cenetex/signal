import test from 'node:test'
import assert from 'node:assert/strict'
import { society, pulse, deed, decree, actions } from './society.mjs'

const copy=g=>JSON.parse(JSON.stringify(g))
const local=(g,kind)=>actions(g).find(a=>a.kind===kind)
const skip=(g,n)=>{for(let i=0;i<n;i++) pulse(g)}

test('the first three liners show security, exposure and a guaranteed ambush',()=>{
  for(const seed of [7,32,255,12345678]){
    const g=society(seed)
    const [safe,exposed,den]=g.stars[0].links.map(id=>g.stars[id])
    assert.equal(g.empires.length,5)
    assert.deepEqual([safe.owner,exposed.owner,den.owner],[1,0,4])
    assert.equal(safe.danger,0)
    assert.ok(safe.patrol>0)
    assert.ok(!exposed.patrol && exposed.danger>0 && exposed.danger<100)
    assert.equal(den.danger,100)
    assert.equal(new Set(g.stars.map(s=>s.captain)).size,32)
    assert.ok(g.stars.every(s=>s.known>0))
  }
})

test('a port remembers local favours independently of flag trust',()=>{
  const g=society()
  const before=copy(g)
  assert.deepEqual(actions(g,4),[])
  assert.ok(decree(g,'pledge',4))
  assert.ok(decree(g,'claim'))
  assert.deepEqual(g,before)
  for(const id of [0,1,2,3,6]){
    deed(g,'visit',id)
    const e=g.empires[g.stars[id].owner]
    if(g.faction!==e.id) decree(g,'pledge')
    for(let i=0;i<4;i++) deed(g,'ore')
    assert.equal(local(g,'claim').reason,'')
    decree(g,'claim')
    assert.ok(g.leader)
    assert.equal(e.leader,'You')
    deed(g,'visit',5)
    decree(g,'resign')
    assert.equal(e.leader,e.successor)
    assert.equal(g.leader,false)
  }
  deed(g,'visit',4)
  decree(g,'pledge')
  assert.equal(g.empires[1].trust,8)
  assert.ok(local(g,'claim').reason)
  deed(g,'build')
  deed(g,'rescue')
  decree(g,'claim')
  assert.equal(g.leader,true)
})

test('a neutral captain can settle empty space then dispatch a physical fleet as leader',()=>{
  const g=society()
  const site=g.stars.find(s=>!s.pop)
  deed(g,'visit',site.id)
  assert.ok(local(g,'settle').reason)
  deed(g,'ore')
  const stock=site.stock
  decree(g,'settle')
  assert.equal(site.stock,stock-4)
  assert.equal(site.pop,1)
  assert.equal(site.owner,0)
  deed(g,'visit',0)
  deed(g,'build')
  deed(g,'rescue')
  decree(g,'claim')
  const capital=g.stars[0]
  const initial={ships:capital.ships,stock:capital.stock}
  assert.equal(local(g,'dispatch').reason,'')
  decree(g,'dispatch')
  assert.equal(g.fleets.length,1)
  const f=g.fleets[0]
  assert.deepEqual([f.owner,f.from,f.eta,f.ships],[0,0,1,2])
  assert.equal(initial.stock-capital.stock,5)
  assert.equal(initial.ships-capital.ships,2)
  assert.equal(local(g,'dispatch'),undefined)
  pulse(g)
  assert.ok(!g.fleets.includes(f))
  assert.equal(g.stars[f.to].rumour.length>0,true)
})

test('the watch between a raid sighting and landfall lets the pilot buy protection',()=>{
  const g=society()
  skip(g,2)
  const raid=g.fleets.find(f=>f.from===6 && f.to===5)
  assert.equal(raid.kind,'raid')
  deed(g,'visit',raid.to)
  const safe=copy(g)
  const initial=safe.stars[5].stock
  decree(safe,'patrol')
  assert.equal(safe.stars[5].stock,initial-3)
  assert.equal(safe.stars[5].danger,0)
  pulse(safe)
  pulse(g)
  assert.ok(g.stars[5].cores<safe.stars[5].cores)
  assert.equal(safe.stars[6].paid,0)
  assert.equal(g.stars[6].paid,1)
  assert.ok(g.dragon.hoard>safe.dragon.hoard)
  skip(safe,4)
  assert.ok(safe.stars[5].danger>0)
})

test('pilots can buy passage with a single core, protecting a nest from the dragon',()=>{
  const g=society()
  const before=g.stars[0].cores
  decree(g,'tribute')
  assert.equal(g.stars[0].cores,before-1)
  assert.equal(g.dragon.hoard,1)
  assert.equal(g.stars[6].paid,1)
  const saved=copy(g)
  decree(g,'tribute')
  assert.deepEqual(g,saved)
  // Isolate the reckoning from traffic and require arrears everywhere else.
  const control=copy(g)
  pulse(control)
  g.dragon.due=2
  const debts=g.stars.filter(s=>s.goblins>0&&!s.paid)
  pulse(g)
  assert.equal(g.stars[6].goblins,control.stars[6].goblins)
  const prior=s=>control.stars[s.id].goblins
  assert.ok(debts.every(s=>s.goblins===Math.floor(prior(s)/2)))
  assert.equal(g.dragon.culled,debts.reduce((n,s)=>n+prior(s)-s.goblins,0))
  assert.equal(g.dragon.paid,0)
  assert.equal(g.dragon.hoard,1)
})

test('a stolen convoy leaves salvage, saving one rallies patrols',()=>{
  const g=society()
  deed(g,'visit',5)
  const s=g.stars[5], den=g.stars[6]
  const before=s.stock
  deed(g,'loss',5,3)
  assert.equal(before-s.stock,3)
  assert.equal(s.lost,3)
  assert.equal(g.empires[4].trust,0)
  const ships=den.ships
  deed(g,'defend',5,2)
  assert.equal(den.ships,ships-2)
  assert.equal(s.danger,0)
  assert.equal(s.renown,1)
  assert.equal(g.empires[0].trust,3)
})

test('raiding for Blackwake costs local goodwill and cannot be repeated this watch',()=>{
  const g=society()
  deed(g,'visit',4)
  decree(g,'pledge')
  deed(g,'visit',5)
  deed(g,'rescue')
  decree(g,'raid')
  assert.equal(g.empires[0].trust,1)
  assert.equal(g.empires[4].trust,3)
  const after=copy(g)
  decree(g,'raid')
  assert.deepEqual(g,after)
})

test('the core ledger balances over long runs and one save replay is deterministic',()=>{
  for(const seed of [1,7,37,212]){
    const g=society(seed)
    skip(g,17)
    const saved=copy(g)
    let wars=0
    for(let i=0;i<150;i++){
      if(g.fleets.some(f=>f.kind==='siege')) wars++
      pulse(g)
      assert.equal(g.dragon.forged,g.dragon.hoard+g.stars.reduce((n,s)=>n+s.cores,0))
      assert.ok(g.dragon.paid<=g.dragon.demand)
      assert.ok(g.stars.every(s=>s.stock>=0 && s.ships>=0 && s.scrap>=0 && s.danger>=0 && s.danger<=100))
    }
    skip(saved,150)
    assert.deepEqual(g,saved)
    assert.ok(wars && g.dragon.culled>0 && g.dragon.hoard>0)
    assert.ok(g.empires.every(e=>e.tech>0))
    assert.ok(g.log.length<=64)
  }
})
