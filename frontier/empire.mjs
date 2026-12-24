// One JSON snapshot per campaign. Strategy has no wall-clock input. The same
// legality checks, costs, combat and victory rules apply to all four seats.
import { galaxy, rng } from './galaxy.mjs'
import { plan } from './rivals.mjs'

export const works = {
  mine: ['Foundry',14,3,'+4 metal each turn'],
  lab: ['Observatory',16,3,'+4 science each turn'],
  farm: ['Hydroponics',10,2,'+3 growth each turn'],
  port: ['Shipyard',18,4,'Build squadrons in one turn'],
  fort: ['Bastion',14,3,'+30 defence in battle'],
  ship: ['Squadron',12,2,'Launch three ships']
}

export const techs = {
  drills:['Deep cores',20,null,'Each foundry yields 2 extra metal'],
  fusion:['Fusion',48,'drills','Each colony yields 2 extra credits'],
  automation:['Automata',96,'fusion','Construction runs at double speed'],
  optics:['Long lenses',20,null,'Save 5 credits on every survey'],
  archives:['Archives',48,'optics','Each observatory yields 2 extra science'],
  ascension:['Ascension',144,'archives','Hold four relics for three turns to transmit the final signal'],
  armor:['Armour',20,null,'Add 10 defence to each colony'],
  lasers:['Pulse lasers',48,'armor','Add 3 power per ship'],
  carriers:['Carriers',96,'lasers','Add 3 more power per ship. Cross any lane in one turn']
}
const flags = [
  ['Prospect Union','#86ffdb','Free pilots'],
  ['Meridian Combine','#ffad63','Industry and rapid settlement'],
  ['Orison Choir','#bba4ff','Research and diplomacy'],
  ['Vigil Guard','#ff708d','Conquest and fleet power']
]
const has=(e,k)=>e.tech.includes(k)
const built=(s,k)=>s.buildings.includes(k)
export const holdings=(g,i)=>g.stars.filter(s=>s.owner===i)
export const strength=e=>10+3*has(e,'lasers')+3*has(e,'carriers')
export const defence=(s,e)=>s.ships*strength(e)+2*s.pop+30*built(s,'fort')+10*has(e,'armor')
export const growthCost=s=>12+4*s.pop
export const duration=(s,e,key)=>Math.ceil((key==='ship' && built(s,'port') ? 1 : works[key][2])/(has(e,'automation')?2:1))
export const flightTime=(a,b,e)=>has(e,'carriers') || Math.hypot(a.x-b.x,a.y-b.y)<146 ? 1 : 2
const alive=(g,i)=>g.stars.some(s=>s.owner===i)
function report(g,text,star=null) {
  g.log.unshift({turn:g.turn,text,star})
  g.log.length=Math.min(g.log.length,80)
}
function reveal(g,e,s) {
  e.known[s.id]=2
  for(const j of s.links) if(!e.known[j]) e.known[j]=1
  if(!e.id) for(const j of [s.id,...s.links]) g.stars[j].known=e.known[j]
}
function settle(g,e,s,home=false) {
  Object.assign(s,{owner:e.id,ships:home?8:2,pop:home?4:1,growth:0,queue:null,focus:'balanced',buildings:[]})
  reveal(g,e,s)
  if(!e.id || s.known) report(g,e.name+' settled '+s.name+'.',s.id)
}
export function campaign(seed=7) {
  const stars=galaxy(seed).map(s=>({...s,known:0,owner:-1,pop:0,ships:0,buildings:[],queue:null}))
  const empires=flags.map(([name,color,style],id)=>({id,home:id,name,color,style,
    known:stars.map(()=>0),metal:38,credits:40,science:12,tech:[],surveyed:0,ready:1}))
  const relations=flags.map(()=>flags.map(()=>({status:'peace',trust:40,since:1,until:10})))
  const g={version:1,seed,stars,empires,relations,turn:1,location:0,fleets:[],log:[],outcome:null,sortie:null}
  for(const e of empires) settle(g,e,stars[e.home],true)
  for(const e of empires) for(const j of [0,1,2,3]) {
    if(!e.known[j]) e.known[j]=1
    stars[j].known=empires[0].known[j]
  }
  report(g,'Your first three signals are in range. Survey a neighbour, then charter a colony.')
  return g
}

export function yieldAt(s,e) {
  const specialists=Math.ceil(s.pop/3)
  return {
    metal:1+s.ore+specialists+built(s,'mine')*(4+2*has(e,'drills'))+2*(s.focus==='industry'),
    science:s.science+specialists+built(s,'lab')*(4+2*has(e,'archives'))+2*(s.focus==='science'),
    credits:3+s.pop+2*has(e,'fusion')-Math.floor(s.ships/6),
    growth:s.pop>=10?0:Math.max(0,1+s.food+3*built(s,'farm')-(s.focus==='balanced'?0:2))
  }
}
export function income(g,i) {
  const e=g.empires[i], sum={metal:0,science:0,credits:0}
  for(const s of holdings(g,i)) {
    const y=yieldAt(s,e)
    for(const k of Object.keys(sum)) sum[k]+=y[k]
  }
  for(const [j,r] of g.relations[i].entries()) if(alive(g,j)){
    if(r.status==='trade') sum.credits+=5
    if(r.status==='alliance') { sum.credits+=7; sum.science+=3 }
  }
  return sum
}
export function standings(g) {
  return g.empires.map(e=>{
    const colonies=holdings(g,e.id)
    const total=k=>colonies.reduce((n,s)=>n+s[k],0)
    const relics=colonies.filter(s=>s.relic).length
    const ships=total('ships')+g.fleets.filter(f=>f.owner===e.id).reduce((n,f)=>n+f.ships,0)
    const allies=g.relations[e.id].filter((r,j)=>alive(g,j)&&r.status==='alliance').length
    const score=colonies.length*12+total('pop')*2+ships+8*e.tech.length+relics*10+allies*12
    return {id:e.id,worlds:colonies.length,relics,ships,allies,score,pop:total('pop')}
  })
}
function victory(g) {
  const ranks=standings(g).filter(r=>r.worlds).sort((a,b)=>b.score-a.score)
  for(const r of ranks) {
    let reason
    if(ranks.length===1) reason='Last empire'
    else if(r.worlds>=16) reason='Galactic dominion'
    else if(g.empires[r.id].transmit>=3 && r.relics>=4) reason='Final signal'
    else if(ranks.length>=3 && r.worlds>=8 && r.allies===ranks.length-1) reason='United charter'
    else if(g.turn>=100) reason='Centennial score'
    if(reason) return {winner:r.id,reason,turn:g.turn}
  }
  if(!alive(g,0)) return {winner:null,reason:'Last colony lost',turn:g.turn}
  return null
}

// Relationships are written in both directions, including after a JSON reload.
function relation(g,i,j,patch) {
  Object.assign(g.relations[i][j],patch)
  Object.assign(g.relations[j][i],patch)
}
const terms={trade:35,alliance:70}
function diplomacy(g,e,j,type) {
  const i=e.id, other=g.empires[j],r=g.relations[i][j]
  if(!other || i===j || !alive(g,j)) return 'No active counterpart'
  const label=e.name+' · '+other.name
  if(type==='gift'){
    if(r.gift===g.turn) return 'One grant per turn'
    if(r.status==='war' || r.trust>=100) return 'Gift unavailable'
    if(e.credits<20) return 'Needs 20 credits'
    e.credits-=20
    other.credits+=20
    relation(g,i,j,{gift:g.turn,trust:Math.min(100,r.trust+12)})
    report(g,label+' exchanged a grant. Trust rose.')
    return null
  }
  if(type==='war') {
    if(r.status==='war') return 'Already at war'
    if(g.turn<r.until) return 'Truce through turn '+(r.until-1)
  } else if(type==='peace') {
    if(r.status==='peace') return 'Already at peace'
    if(r.status==='war' && g.turn<r.since+5) return 'Talks open on turn '+(r.since+5)
  } else if(type in terms) {
    if(r.status==='war' || r.status===type || r.status==='alliance') return 'Treaty unavailable'
    if(r.trust<terms[type]) return 'Needs '+terms[type]+' trust'
    if(type==='alliance' && r.status!=='trade') return 'Open trade first'
  } else return 'Unknown treaty'
  const trust=type==='war'?0:type==='peace'?24:r.trust
  relation(g,i,j,{status:type,trust,since:g.turn,until:Math.max(r.until,g.turn+5)})
  report(g,label+' · '+({peace:'Peace signed',war:'War declared',trade:'Trade opened',alliance:'Alliance signed'})[type]+'.')
  return null
}

export function surveyCost(g,i,s) {
  return (s.links.some(j=>g.stars[j].owner===i)?0:10)+(has(g.empires[i],'optics')?0:5)
}

function apply(g,i,cmd) {
  const {type,id,key}=cmd, e=g.empires[i],s=g.stars[id]
  if(!alive(g,i)) return 'No colonies left'
  if(['war','peace','gift','trade','alliance'].includes(type)) return diplomacy(g,e,id,type)
  if(type==='buy' || type==='sell') {
    const buy=type==='buy'
    if(buy && e.credits<30) return 'Needs 30 credits'
    if(!buy && e.metal<10) return 'Needs 10 metal'
    e.credits+=buy?-30:15
    e.metal+=buy?10:-10
    return null
  }
  if(type==='research') {
    if(!Object.hasOwn(techs,key)) return 'Unknown research'
    const [name,cost,pre]=techs[key]
    if(has(e,key)) return 'Already researched'
    if(pre && !has(e,pre)) return 'Requires '+techs[pre][0]
    if(e.science<cost) return 'Needs '+cost+' science'
    e.science-=cost
    e.tech.push(key)
    if(!i) report(g,name+' research complete.')
    return null
  }
  if(!s || !Number.isInteger(id)) return 'Select a system'
  const adjacent=s.links.some(j=>g.stars[j].owner===i)
  if(type==='survey') {
    if(e.known[id]!==1) return 'Choose a detected system'
    const cost=surveyCost(g,i,s)
    if(e.credits<cost) return 'Needs '+cost+' credits'
    e.credits-=cost
    e.surveyed++
    reveal(g,e,s)
    if(s.relic) e.science+=8
    if(!i) report(g,s.name+' surveyed. '+(s.relic?'Ancient transmitter found. +8 science.':s.type+' world.'),id)
    return null
  }
  if(type==='colonize') {
    if(!adjacent || e.known[id]!==2 || s.owner!==-1) return 'Choose an adjacent, surveyed free world'
    if(g.turn<e.ready) return 'Next colony charter on turn '+e.ready
    if(e.credits<12 || e.metal<18) return 'Needs 18 metal and 12 credits'
    e.metal-=18; e.credits-=12; e.ready=g.turn+3
    settle(g,e,s)
    return null
  }
  if(type==='recover') {
    if(s.owner!==i || !s.relic || s.decoded) return 'Requires an untouched relic colony'
    if(!['salvage','study','awaken'].includes(key)) return 'Choose how to use the relic'
    s.decoded=key
    if(key==='salvage') e.metal+=35
    if(key==='study') e.science+=30
    if(key==='awaken') s.ships+=5
    if(!i || s.known===2) report(g,e.name+' recovered a relic at '+s.name+'.',id)
    return null
  }
  if(s.owner!==i) return 'Select one of your colonies'
  if(type==='govern') {
    if(!['manual','develop','defend'].includes(key)) return 'Unknown policy'
    s.policy=key
  } else if(type==='focus') {
    if(!['balanced','industry','science'].includes(key)) return 'Unknown focus'
    s.focus=key
  } else if(type==='build') {
    if(!Object.hasOwn(works,key)) return 'Unknown design'
    if(s.queue || built(s,key)) return 'Occupied construction slot'
    if(e.metal<works[key][1]) return 'Needs '+works[key][1]+' metal'
    e.metal-=works[key][1]
    s.queue={key,left:duration(s,e,key)}
  } else if(type==='cancel' && s.queue) {
    e.metal+=Math.floor(works[s.queue.key][1]*0.75)
    s.queue=null
  } else if(type==='send') {
    const target=g.stars[cmd.to], n=cmd.ships
    if(!s.links.includes(cmd.to) || e.known[cmd.to]!==2 || target.owner<0) return 'Choose an adjacent surveyed colony'
    if(target.owner!==i && g.relations[i][target.owner].status!=='war') return 'Declare war before launching an attack'
    if(!Number.isInteger(n) || n<1 || n>=s.ships) return 'Leave one ship on guard'
    s.ships-=n
    const eta=flightTime(s,target,e)
    g.fleets.push({owner:i,from:id,to:target.id,ships:n,eta,total:eta})
    if(!i || target.owner===0) report(g,e.name+' dispatched '+n+' ships to '+target.name+'. ETA '+eta+'.',target.id)
  } else return 'Order unavailable'
  return null
}

function arrive(g,f) {
  const s=g.stars[f.to], e=g.empires[f.owner], opponent=s.owner
  if(s.owner===f.owner){s.ships+=f.ships; return}
  if(g.relations[f.owner][opponent].status!=='war'){
    const home=holdings(g,f.owner).sort((a,b)=>Math.hypot(a.x-s.x,a.y-s.y)-Math.hypot(b.x-s.x,b.y-s.y))[0]
    if(!home) return
    home.ships+=f.ships
    if(!f.owner) report(g,'Stand down at '+s.name+'. Fleet diverted to '+home.name+'.',s.id)
    return
  }
  const power=f.ships*strength(e), guard=defence(s,g.empires[opponent])
  if(power>guard) {
    s.ships=Math.ceil((power-guard)/strength(e))
    s.owner=f.owner
    s.queue=null
    s.pop=Math.max(1,s.pop-1)
    s.growth=0
    s.focus='balanced'
    s.policy='manual'
    reveal(g,e,s)
  } else s.ships=Math.max(1,s.ships-Math.floor(power/strength(g.empires[opponent])))
  if(s.known===2 || !f.owner || !opponent)
    report(g,s.name+(power>guard?' fell to ':' held by ')+g.empires[s.owner].name+'. '+power+' attack vs '+guard+' defence. '+s.ships+' ships remain.',s.id)
}

function advance(g) {
  const lastOrder=g.log[0]
  const random=rng((g.seed+g.turn*131071)>>>0)
  // The human commits orders first. Rotate rival priority across borders.
  const order=[1,2,3]
  for(let n=2;n>0;n--){
    const k=Math.floor(random()*(n+1))
    ;[order[n],order[k]]=[order[k],order[n]]
  }
  for(const s of holdings(g,0)) {
    if(!s.policy || s.policy==='manual' || s.queue) continue
    const keys=s.policy==='defend'?['fort','port','ship']:['mine','farm','lab','port','fort']
    const key=keys.find(k=>!built(s,k))
    if(key && g.empires[0].metal>=works[key][1]+18) apply(g,0,{type:'build',id:s.id,key})
  }
  for(const i of order) if(alive(g,i)) plan(g,i,c=>apply(g,i,c),random)
  for(const s of g.stars) if(s.owner>0 && s.relic && !s.decoded)
    apply(g,s.owner,{type:'recover',id:s.id,key:['','salvage','study','awaken'][s.owner]})
  g.turn++
  for(const e of g.empires) {
    if(!alive(g,e.id)) continue
    const delta=income(g,e.id)
    for(const k of Object.keys(delta)) e[k]=Math.max(0,e[k]+delta[k])
    for(const s of holdings(g,e.id)){
      s.growth+=yieldAt(s,e).growth
      if(s.growth>=growthCost(s) && s.pop<10){ s.growth-=growthCost(s); s.pop++ }
      if(s.queue && --s.queue.left===0) {
        const k=s.queue.key
        if(k==='ship') s.ships+=3
        else s.buildings.push(k)
        if(!e.id) report(g,s.name+' completed '+works[k][0]+'.',s.id)
        s.queue=null
      }
    }
    for(let j=0;j<e.id;j++) {
      const r=g.relations[e.id][j]
      if(r.status==='trade'||r.status==='alliance') relation(g,e.id,j,{trust:Math.min(100,r.trust+2)})
    }
  }
  // Merge waves with the same allegiance before resolving a siege.
  const arriving=new Map(), enroute=[]
  for(const f of g.fleets) {
    if(--f.eta>0){enroute.push(f);continue}
    const key=f.owner+':'+f.to
    if(arriving.has(key)) arriving.get(key).ships+=f.ships
    else arriving.set(key,f)
  }
  for(const f of [...arriving.values()].sort((a,b)=>Number(g.stars[b.to].owner===b.owner)-Number(g.stars[a.to].owner===a.owner))) arrive(g,f)
  g.fleets=enroute.filter(f=>alive(g,f.owner))
  for(const e of g.empires) {
    const sites=holdings(g,e.id).filter(s=>s.relic).length
    e.transmit=sites>=4 && has(e,'ascension') ? (e.transmit||0)+1 : 0
    if(e.transmit) report(g,e.name+' is broadcasting from four relics. '+e.transmit+' / 3 turns.')
  }
  // Include rival orders made before the clock advanced in the briefing.
  const cutoff=g.log.indexOf(lastOrder)
  g.briefing=g.log.slice(0,cutoff<0?g.log.length:cutoff)
  if(g.stars[g.location].owner!==0){g.location=0; g.sortie=null}
}

export function command(g,cmd) {
  if(g.outcome) return 'Campaign concluded'
  if(cmd.type==='end') advance(g)
  else {
    const failure=apply(g,0,cmd)
    if(failure) return failure
  }
  g.outcome=victory(g)
  return null
}

// Award the first personal delivery of each turn. Cargo profits in the
// cockpit stay separate from the shared reserves shown on the galaxy map.
export function bounty(g,s) {
  return {metal:6+2*s.ore,credits:4,science:2*s.science}
}
export function flightReward(g,event) {
  if(!g || g.outcome || event.playerId!=='local') return ''
  const e=g.empires[0], s=g.stars[g.location]
  let grant
  if(['sell','trade','fabrication'].includes(event.type) && g.paid!==g.turn && s.owner===0) {
    g.paid=g.turn
    grant=bounty(g,s)
  } else if(['link','build','mail'].includes(event.type)) grant={science:6,credits:8}
  else return ''
  for(const [key,n] of Object.entries(grant)) e[key]+=n
  const msg=Object.entries(grant).filter(([,n])=>n).map(([key,n])=>'+'+n+' '+key).join(' · ')
  report(g,s.name+' flight · '+msg,s.id)
  return msg
}
