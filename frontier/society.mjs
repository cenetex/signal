// A watch passes in flight. Every distant port runs the same economy whether
// the pilot is looking or not. Only the pilot's own deeds earn personal trust.
import { galaxy, rng } from './galaxy.mjs'

const houses = [
  ['Free Captains','•','#8ce7db'],
  ['Meridian Combine','▲','#ffb663'],
  ['Orison Choir','◉','#b89fff'],
  ['Vigil Guard','◆','#6cbcff'],
  ['Blackwake','×','#ff718c']
]
const names = ('Bram Kite Nara Quill Ives Bo Rune Kitewell Cael Kit Orra Sen Tern Elm Oka Sol '+
  'Flint Mira Rook Linn Teal Bell Iri Onyx Gale Noor Otis Calla Soto Yara Fen Rai').split(' ')
const den = 4, period = 8
const clamp = (n,max=24)=>Math.max(0,Math.min(n,max))
const near = (g,s)=>s.links.map(i=>g.stars[i])
const best = (array,value)=>array.reduce((a,b)=>!a || value(b)>value(a)?b:a,null)
const watch = (g,s,n)=>(g.turn+s.id)%n===0
const allied = (g,s)=>s.owner===g.faction
const guard = s=>s.guards>0 || s.escort>0
const dens = g=>g.stars.filter(s=>s.owner===den)
const demand = g=>g.dragon.paid+dens(g).filter(s=>!s.paid).length
const report = (g,s,text)=>{
  if(s) s.rumour=text
  g.log.unshift({turn:g.turn,star:s?.id??null,text})
  if(g.log.length>64) g.log.pop()
  return text
}

// A patrol closes the arrival window completely. Ships in port are not on patrol.
function refresh(g){
  for(const s of g.stars){
    s.patrol=s.guards+(s.escort>0?2:0)
    const hunters=near(g,s).filter(t=>t.owner===den).reduce((n,t)=>n+t.ships,0)
    const incoming=g.fleets.some(f=>f.to===s.id && f.owner===den)
    s.danger=guard(s)||s.truce>0?0:s.owner===den?Math.min(100,70+5*s.ships):
      Math.min(95,10+Math.floor(s.stock/2)+4*hunters+(incoming?28:0))
  }
}

export function society(seed=7){
  const random=rng(seed)
  const stars=galaxy(seed)
  const captains=names.slice()
  for(const s of stars){
    const capital=s.id<4
    const region=Math.floor((s.id-4)/7)
    const offset=(s.id-4)%7
    const owner=capital?s.id:s.id===4?1:offset===2?den:region>0 && offset<2?region:0
    const home=owner===den
    const settled=capital||!!owner||s.id===5||random()<0.37
    Object.assign(s,{
      owner,known:s.id<=6?2:1,pop:capital?6:settled?2:0,ships:home||capital?6:settled?3:0,
      captain:captains.splice(Math.floor(random()*captains.length),1)[0],
      stock:capital?12:settled?6:1,cores:settled&&!home?1:0,scrap:2+Math.floor(random()*4),
      goblins:home?4:0,paid:0,guards:owner && !home || s.id===0?1:0,escort:0,truce:0,
      renown:0,rumour:'',visited:s.id===0,development:capital?1:0
    })
  }
  const empires=houses.map(([name,symbol,color],id)=>{
    const leader=stars.find(s=>s.owner===id).captain
    return {name,symbol,color,id,leader,successor:leader,trust:0,tech:0,science:0}
  })
  const dragon={due:1+period,demand:dens({stars}).length,paid:0,hoard:0,
    forged:stars.reduce((n,s)=>n+s.cores,0),culled:0}
  const g={seed,turn:1,location:0,stars,empires,dragon,fleets:[],log:[],faction:0,leader:false}
  refresh(g)
  report(g,stars[0],stars[0].captain+' at Prospect · Ore deliveries earn trust. Watch the unpatrolled lanes.')
  return g
}

function service(g,s,points){
  s.renown=clamp(s.renown+1,20)
  const e=g.empires[s.owner]
  e.trust=clamp(e.trust+points,99)
  return s.captain+' · '+e.name+' trust '+e.trust+' · '+s.renown+(s.renown===1?' local favour':' local favours')
}

// Cores cannot be bought with credits. A nest eats scrap and trades recovered
// metal to brigands for cores. It alone can reach the dragon's hoard.
function tithe(g,nest,source){
  source.cores--
  nest.paid++
  g.dragon.paid++
  g.dragon.hoard++
  nest.stock=clamp(nest.stock+2)
  return 'Void goblins at '+nest.name+' carried a core to the dragon.'
}

function raid(g,target,base,amount=4){
  const stolen=Math.min(amount,target.stock)
  target.stock-=stolen
  target.scrap=clamp(target.scrap+2)
  if(!base) return 'Raiders scattered with '+stolen+' stores.'
  base.stock=clamp(base.stock+stolen)
  base.ships=clamp(base.ships+1,10)
  const core=target.cores>0
  if(core){target.cores--;base.cores++}
  return base.name+' raiders took '+stolen+' stores'+(core?' and a core':'')+' from '+target.name+'.'
}

export function deed(g,kind,id=g.location,amount=1){
  const s=g.stars[id]
  if(!s) return ''
  const n=Number.isFinite(amount)?clamp(Math.floor(amount),192):1
  let text
  if(kind==='visit'){
    g.location=id
    s.known=2
    for(const t of near(g,s)) t.known=2
    if(!s.visited){
      s.visited=true
      g.empires[g.faction].science+=s.relic?8:2
      text=s.name+' surveyed · '+(s.relic?'Relic signal +8':'Charts +2')+' research'
    } else return s.rumour||s.captain+' · Welcome back to '+s.name+'.'
  } else if(kind==='ore' || kind==='build' || kind==='rescue'){
    s.stock=clamp(s.stock+(kind==='ore'?n*3:2))
    if(kind==='ore') s.scrap=clamp(s.scrap+n)
    if(kind==='build') s.development=clamp(s.development+1,3)
    if(kind==='rescue') s.ships=clamp(s.ships+1,10)
    text=service(g,s,kind==='ore'?2:4)
  } else if(kind==='screen'){
    s.escort=Math.max(s.escort,3)
    text=s.name+' · Fleet patrol for 3 watches'
  } else if(kind==='defend'){
    const base=best([s,...near(g,s)].filter(t=>t.owner===den),t=>t.ships)
    if(base) base.ships=Math.max(1,base.ships-n)
    s.scrap=clamp(s.scrap+n)
    s.escort=Math.max(s.escort,3)
    text=s.name+' safe for 3 watches · '+service(g,s,3)
  } else if(kind==='plunder' || kind==='loss'){
    const base=best(dens(g).filter(t=>t!==s),t=>s.links.includes(t.id)?100:t.ships)
    if(kind==='loss'){
      s.scrap=clamp(s.scrap+n)
      s.lost=(s.lost||0)+n
    }
    text=raid(g,s,base,kind==='loss'?n:4)
    if(kind==='plunder'){
      const e=g.empires[s.owner]
      if(s.owner!==den) e.trust=clamp(e.trust-3,99)
      g.empires[den].trust=clamp(g.empires[den].trust+3,99)
      s.lastRaid=g.turn
    }
  } else if(kind==='tribute'){
    const nest=best(dens(g),t=>100*(t.paid===0)+10*(t===s||s.links.includes(t.id))+t.goblins)
    if(s.truce) return 'Already under truce.'
    if(!s.cores||!nest||nest.paid) return 'No unpaid nest in reach of this core.'
    text=tithe(g,nest,s)+' Passage protected for 4 watches.'
    s.truce=4
    g.empires[den].trust=clamp(g.empires[den].trust+2,99)
  } else return ''
  refresh(g)
  return report(g,s,text)
}

export function actions(g,id=g.location){
  if(id!==g.location || !g.stars[id]) return []
  const s=g.stars[id], e=g.empires[s.owner], us=g.empires[g.faction]
  const options=[]
  const add=(kind,label,reason)=>options.push({kind,label,reason:reason||''})
  if(s.pop && !allied(g,s)) add('pledge','Join '+e.name,g.leader?'Give up command first':'')
  if(s.pop && allied(g,s) && !g.leader)
    add('claim','Take command',e.trust<8||s.renown<2?'Need 8 trust, 2 local favours':'')
  if(s.pop && !guard(s)) add('patrol','Hire patrol · 3 stores',s.stock<3?'Need 3 stores':'')
  if(!s.pop || !allied(g,s) && s.id>=4)
    add('settle',(s.pop?'Recruit for ':'Found for ')+us.name,
      !s.pop&&!s.renown?'Make a delivery first':s.pop&&!g.leader?'Take command first':
      s.pop&&s.renown<2?'Need 2 local favours':s.stock<4?'Need 4 stores':'')
  if(s.cores && dens(g).some(t=>!t.paid))
    add('tribute','Bargain · 1 core',s.truce?'Protected for '+s.truce+' more watches':'')
  if(s.pop && s.owner!==den && !allied(g,s))
    add('raid','Raid for Blackwake',guard(s)?'Patrol on station':s.truce?'Under truce':
      s.lastRaid===g.turn?'Already raided':!s.stock&&!s.cores?'Stores empty':'')
  if(g.leader && allied(g,s) && s.pop){
    const target=destination(g,s)
    if(target) add('dispatch',(s.owner===den?'Raid ':target.pop?'Contest ':'Settle ')+target.name+' · 5 stores',
      s.stock<5||s.ships<3?'Need 5 stores and 3 ships':'')
  }
  if(g.leader) add('resign','Give up command')
  return options
}

function occupy(s,owner){
  s.owner=owner
  s.goblins=owner===den?3:0
  s.paid=0
  s.ships=3
  s.guards=owner && owner!==den?1:0
  s.pop=Math.max(1,s.pop)
  s.held=5
}

export function decree(g,kind,id=g.location){
  const order=actions(g,id).find(a=>a.kind===kind)
  if(!order || order.reason) return order?.reason||'Order unavailable'
  const s=g.stars[id], e=g.empires[s.owner]
  let text
  if(kind==='claim'){
    g.leader=true
    e.leader='You'
    text=s.captain+' backs you. You command '+e.name+'.'
  } else if(kind==='resign'){
    g.leader=false
    const old=g.empires[g.faction]
    old.leader=old.successor
    text=old.leader+' resumes command.'
  } else if(kind==='pledge'){
    g.faction=e.id
    text='Flying with '+e.name+' · '+e.leader+' commands.'
  } else if(kind==='settle'){
    s.stock-=4
    occupy(s,g.faction)
    g.dragon.demand=demand(g)
    text=s.name+' joined '+g.empires[g.faction].name+'.'
  } else if(kind==='dispatch'){
    return launch(g,s,destination(g,s))
  } else if(kind==='patrol'){
    s.stock-=3
    s.escort=5
    text=s.name+' · Arrival patrol for 5 watches.'
  } else return deed(g,kind==='raid'?'plunder':kind,id)
  refresh(g)
  return report(g,s,text)
}

// A fleet first appears on the lane. The destination has one watch to put
// up a guard. The order is cancelled if the source changes hands en route.
function destination(g,s){
  if(g.fleets.some(f=>f.from===s.id)) return null
  const raider=s.owner===den
  const candidates=near(g,s).filter(t=>{
    if(g.fleets.some(f=>f.to===t.id)) return false
    if(raider) return t.pop && t.owner!==den && !guard(t) && !t.truce && (t.stock || t.cores)
    if(t.id<4 || t.held || t.id===4 && g.turn<=8) return false
    return !t.pop || t.owner!==s.owner
  })
  return best(candidates,t=>{
    if(raider) return t.stock+8*t.cores-2*t.ships
    const appeal=s.owner===1?3*t.ore:s.owner===2?3*t.science+8*t.relic:
      s.owner===3?t.links.length+6*(t.owner===den):t.food
    return appeal+(!t.pop?10:0)-t.ships+t.stock/3
  })
}

function launch(g,s,t){
  const raid=s.owner===den
  s.stock-=raid?Math.min(5,s.stock):5
  s.ships-=2
  g.fleets.push({from:s.id,to:t.id,owner:s.owner,ships:2,eta:1,total:1,
    kind:raid?'raid':t.pop?'siege':'charter'})
  refresh(g)
  return report(g,t,s.name+' → '+t.name+' · '+(raid?'Blackwake raid':g.empires[s.owner].name+' expedition')+' next watch.')
}

function land(g,f,random){
  const s=g.stars[f.from], t=g.stars[f.to]
  if(s.owner!==f.owner) return
  if(f.kind==='raid'){
    if(guard(t)||t.truce||t.owner===den){
      t.scrap=clamp(t.scrap+2)
      report(g,t,t.captain+' turned away the '+s.name+' raid.')
    } else {
      s.ships=clamp(s.ships+f.ships,10)
      report(g,t,raid(g,t,s))
    }
    return
  }
  const attackers=g.empires[f.owner]
  // Small forces sometimes turn away. A port that knows its pilot by
  // name has an advantage negotiating a friendly change of flag.
  const reaction=Math.floor(random()*6)+Math.floor(random()*6)+2
  const support=allied(g,s)?Math.min(3,t.renown):0
  const wall=t.ships+(guard(t)?3:0)+(allied(g,t)?Math.min(3,t.renown):0)
  if(!t.pop || reaction+attackers.tech+support>5+wall){
    occupy(t,f.owner)
    report(g,t,t.captain+' raised the colours of '+attackers.name+' at '+t.name+'.')
  } else {
    t.scrap=clamp(t.scrap+2)
    t.ships=Math.max(1,t.ships-1)
    report(g,t,t.captain+' held '+t.name+' against '+attackers.name+'.')
  }
}

function produce(g,s,background){
  if(!s.pop) return
  const e=g.empires[s.owner]
  // Refining leaves waste in the belt. Shared research changes the rate
  // of extraction, ship construction, then the number of permanent guards.
  const income=1+(s.ore>=2)+(s.owner===1)+(e.tech>=1)
  s.stock=clamp(s.stock+income-Math.floor(s.pop/5)-s.guards)
  s.scrap=clamp(s.scrap+(watch(g,s,2)?1:0))
  if(s.owner===den) return
  if(!s.stock && s.id>=4){
    s.guards=0
    s.pop=Math.max(1,s.pop-1)
  }
  if(s.stock>=7 && s.pop<4+s.food && watch(g,s,4)){
    s.stock-=3
    s.pop++
  }
  if(s.stock>=6 && s.cores<2 && watch(g,s,s.relic?3:6)){
    s.stock-=3
    s.cores++
    g.dragon.forged++
  }
  if(s.stock>=5 && s.ships<6 && watch(g,s,e.tech>=2?2:4)){
    s.stock-=2
    s.ships++
  }
  if(s.stock>=8 && s.development<3 && watch(g,s,5)){
    s.stock-=4
    s.development++
  }
  if(s.owner && s.ships>=3 && s.stock>=4 && s.development>0)
    s.guards=1+Number(e.tech===3 && s.stock>=12)
  if(!background) e.science+=s.science+s.development+2*(s.owner===2)
}

function scavengers(g,s,background){
  // Void goblins harvest the richest nearby wreck field. They eat the
  // scrap, not the cores. Den ships sell stolen cores to the fed nest.
  const t=best([s,...near(g,s)],v=>v.scrap-(guard(v)?3:0))
  const need=Math.ceil(s.goblins/3)
  const food=Math.min(need,t.scrap)
  t.scrap-=food
  if(!background) g.empires[den].science+=food
  if(food<need){
    s.goblins=Math.max(1,s.goblins-1)
    if(s.goblins===1) s.ships=Math.max(1,s.ships-1)
    return
  }
  if(watch(g,s,3)){
    s.goblins=clamp(s.goblins+1,9)
    s.ships=clamp(s.ships+1,10)
  }
  if(t!==s && food>1) report(g,t,'Void goblins from '+s.name+' stripped '+t.name+' of '+food+' scrap.')
  if(s.cores && !s.paid) report(g,s,tithe(g,s,s))
}

function reckoning(g){
  const d=g.dragon
  if(g.turn===d.due-2){
    const debt=dens(g).filter(s=>!s.paid)
    if(debt.length) report(g,null,'Dragon due in 2 watches · '+debt.map(s=>s.name).join(', ')+' owe a core each.')
  }
  if(g.turn!==d.due) return
  for(const s of dens(g)){
    if(!s.paid){
      const lost=Math.ceil(s.goblins/2)
      s.goblins-=lost
      s.ships=Math.max(1,s.ships-2)
      d.culled+=lost
      const fled=s.goblins===0
      if(fled) occupy(s,0)
      report(g,s,'The dragon ate '+lost+' void goblins at '+s.name+'.'+(fled?' Blackwake fled.':''))
    }
    s.paid=0
  }
  d.due+=period
  d.paid=0
}

function advance(g,e,background){
  const ports=g.stars.filter(s=>s.owner===e.id && s.pop)
  if(!background && e.tech<3 && e.science>=60*(e.tech+1)){
    e.science-=60*(e.tech+1)
    const discovery=['deep mining','modular yards','patrol relays'][e.tech++]
    report(g,null,e.name+' developed '+discovery+'.')
  }
  if(e.id===den){
    for(const s of ports){
      if(s.ships<3 || !watch(g,s,3)) continue
      const t=destination(g,s)
      if(t) launch(g,s,t)
    }
    return
  }
  if(!e.id) return
  // Distant possessions can secede. Familiar captains in loyal ports stay.
  // A larger domain risks more breakaways, keeping the frontier contested.
  const excess=ports.length-(5+e.tech)
  if(excess>0 && watch(g,e,Math.max(3,period+1-excess))){
    const frontier=ports.filter(t=>t.id>=4 && !t.held && t.renown<2 && !t.links.includes(e.id))
    const free=best(frontier,t=>10*near(g,t).filter(n=>n.owner!==e.id).length-t.ships)
    if(free){
      occupy(free,0)
      report(g,free,free.captain+' refused the '+e.name+' levy. '+free.name+' is free.')
    }
  }
  if(!watch(g,e,e.id===3?3:4)) return
  const source=best(ports.filter(s=>s.owner===e.id && s.stock>=5 && s.ships>=3 && destination(g,s)),
    s=>s.stock+s.ships+s.development)
  if(source) launch(g,source,destination(g,source))
}

// A revisited sector owes local production, raids and tribute. Shared
// faction research has already advanced during these same watches.
export function pulse(g,background=false){
  const random=rng((g.seed+131071*(++g.turn))>>>0)
  const first=g.log[0]
  for(const f of g.fleets) land(g,f,random)
  g.fleets=[]
  for(const s of g.stars){
    if(s.escort) s.escort--
    if(s.truce) s.truce--
    if(s.held) s.held--
    produce(g,s,background)
  }
  for(const s of dens(g)) scavengers(g,s,background)
  reckoning(g)
  // A rich, unguarded road can tempt even a free captain to turn brigand.
  // Splinter crews occupy one camp at a time, never capital worlds.
  if(dens(g).length<4 && g.turn%5===0){
    const s=best(g.stars.filter(t=>t.id>6 && !t.owner && !t.held && !guard(t) && !t.renown),
      t=>near(g,t).reduce((n,p)=>n+(!guard(p)?p.stock:0),0)+t.scrap)
    if(s){
      occupy(s,den)
      report(g,s,s.captain+' raised Blackwake colours at '+s.name+'.')
    }
  }
  for(const e of g.empires) advance(g,e,background)
  g.dragon.demand=demand(g)
  refresh(g)
  const cutoff=g.log.indexOf(first)
  const news=cutoff<0?g.log:g.log.slice(0,cutoff)
  const item=news.find(r=>r.star===g.location)||news.find(r=>r.text.startsWith('Dragon due'))||news.find(r=>r.star===null)||
    news.find(r=>g.stars[g.location].links.includes(r.star))||news[0]
  return item?.text||''
}
