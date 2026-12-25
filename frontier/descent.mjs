import { commission, hullProgress } from './yards.mjs'
import { foundation, establish } from './ports.mjs'
import { deed } from './society.mjs'

// Only the active helm and the next bay are physical here. Higher-order
// traffic lives in the renderer. Each latch takes exactly one ship aboard.
import { makeField, bay, missionKind } from './range.mjs'

export const active=g=>g?.helms?.at(-1)
export const rank=n=>['Tug','Carrier','Warship','Citadel','Ark','Crownship'][n] || 'Tier '+n
export const layer=g=>active(g)?.level||0
const star=g=>g.stars[g.location]
const seedAt=(g,n)=>(g.seed^Math.imul(g.location+1,1619)^Math.imul(n,104729))>>>0

// Save the hulls a pilot already commanded before flight contracts existed.
export function registerFleet(g){
  if(g.construction) return
  g.construction={}
  const local=star(g)
  const old=[...(g.helms||[]),...Object.values(local.hangars||{})]
  const depth=Math.max(g.voyage?.commandDepth||0,...old.map(f=>f.level))
  for(let n=1;n<=depth;n++){
    if(g.ships?.some(h=>h.level===n)) continue
    const ship=old.find(f=>f.level===n)?.ship
    const ships=g.ships??=[]
    ships.push({id:'legacy-'+n,level:n,name:ship?.name??local.name+' '+rank(n),
      capacity:ship?.capacity??48,color:g.empires[g.faction].color,owner:g.faction})
  }
}

const workName=n=>!n?'ferrite':{freight:'ore',patrol:'convoys',recovery:'core'}[missionKind(n)]
const workGoal=n=>!n?1:{freight:4,patrol:2,recovery:1}[missionKind(n)]
const task=n=>!n?'Tow ferrite home':{
  freight:'Deliver ore to the exchange. Refining adds 2 toward the build.',
  patrol:'Reach the named freighter. Escort it or intercept Blackwake.',
  recovery:'Return a stranded hauler’s drive core to the exchange.'
}[missionKind(n)]

// A pilot has one fleet project across all ports. Work on both decks can
// arrive in either order. A finished delivery can only serve one hull.
export function projectView(g){
  const top=(g.ships||[]).reduce((n,s)=>Math.max(n,s.level),0)
  const level=top+1, name=rank(level), here=layer(g)
  const c=g.construction?.level===level?g.construction:{units:0,support:0}
  const need=workGoal(top), lower=top>=2?1:0
  const y=star(g).yard
  const paid=y?.job && hullProgress(y)
  if(paid?.level===level) return {level,name,paid:true,progress:paid.progress,
    label:name+' · '+Math.floor(100*paid.progress)+'%',hint:'Yard crews are fitting your hull. Haul ore to speed production.'}
  const units=c.units, support=c.support
  const source=units<need?top:top-1
  const supporting=here===top-1 && support<lower
  const target=supporting?here:source
  const label=name+' · '+units+'/'+need+' '+workName(top)
  const line=lower?rank(top-1)+' support '+support+'/1':''
  const requires=foundation(g,level)
  const hint=units===need && support===lower && requires?requires:target<here?'Undock to '+rank(target)+' · '+task(target):
    target>here?'Dock into '+rank(here+1)+' to continue building the '+name+'.':task(target)
  return {level,name,units,need,support,lower,label,line,hint,requires,
    progress:(units+support)/(need+lower+Number(!!requires))}
}

export function contribute(g,units){
  if(!Number.isSafeInteger(units) || units<1 || g.voyage) return ''
  const p=projectView(g), n=layer(g)
  if(p.paid) return ''
  if(n===p.level-1 && p.units<p.need) p.units=Math.min(p.need,p.units+units)
  else if(n===p.level-2 && p.support<p.lower) p.support++
  else return ''
  g.construction={level:p.level,units:p.units,support:p.support}
  if(p.units<p.need || p.support<p.lower){
    const next=projectView(g)
    return next.label+' · '+(next.units===next.need?next.hint:next.line||next.hint)
  }
  return finishProject(g) || p.requires
}

// Freight may arrive after the pilot's work is finished. Check at watch
// boundaries and after orders, without consuming another delivery.
export function finishProject(g){
  if(g.voyage || !g.construction?.level) return ''
  const p=projectView(g)
  if(p.paid || p.units!==p.need || p.support!==p.lower || p.requires) return ''
  g.construction={}
  deed(g,'build')
  const benefit=establish(g,p.level)
  deed(g,'screen')
  commission(g,star(g),{level:p.level,name:p.name,capacity:p.level<=2?48:96})
  return p.name+' launched · '+benefit
}

function vessel(g,n) {
  const local=star(g), own=g.ships?.findLast(h=>h.level===n)
  const waiting=local.hangars?.[n]?.ship
  if(waiting && (!own || own.id===waiting.id)){
    const {level,id,owned,name,flag,color,capacity,loaded}=waiting
    return {level,id,owned,name,flag,color,capacity,loaded}
  }
  const flag=own?.owner??local.owner
  const capacity=own?.capacity??(n===1?48:96)
  return {level:n,id:own?.id??'duty-'+n,owned:own?.id,
    name:own?.name??local.name+' '+rank(n),flag,color:g.empires[flag].color,
    capacity,loaded:Math.round(capacity*.65)}
}

export function dock(g) {
  const field=active(g), level=layer(g)+1
  const point=field?bay(field):{x:230,y:star(g).yard?.job?128:-122}
  const ship=vessel(g,level)
  if(!ship.owned) {
    ship.building=true
    ship.progress=projectView(g).progress
  }
  return {...ship,...point,angle:0,r:field?120:150,kind:'dock'}
}

export function inReach(p,b){
  return Math.hypot(p.x-b.x,p.y-b.y)<=b.r
}

function park(ship){
  Object.assign(ship,{vx:0,vy:0,turn:0,boost:false,thrust:false,braking:false,reverse:false,backHeld:false,stopping:false})
}

function board(g,ship){
  const local=star(g), saved=local.hangars?.[ship.level]
  const field=saved??makeField(seedAt(g,ship.level),ship)
  if(saved){
    delete local.hangars[ship.level]
    if(field.ship.id!==ship.id) Object.assign(field.ship,ship)
  }
  park(field.ship)
  ;(g.helms??=[]).push(field)
  return field
}

export function latch(g,pilot) {
  const p=active(g)?.ship??pilot
  const b=dock(g)
  if(g.voyage || b.building || p.tow || p.respawn || p.beam || !inReach(p,b)) return false
  park(p)
  board(g,vessel(g,layer(g)+1))
  return true
}

export function undock(g,pilot){
  if(g.voyage || !active(g)) return false
  const field=g.helms.pop()
  park(field.ship)
  const hangars=star(g).hangars??={}
  hangars[field.level]=field
  const p=active(g)?.ship??pilot
  park(p)
  // A jump can replace every local field. Always emerge at this bay,
  // even when the arriving captain has never flown at this port.
  const b=dock(g)
  if(!inReach(p,b)) {
    p.x=b.x-(active(g)?106:38)
    p.y=b.y+(active(g)?0:Math.sign(-b.y)*122)
    p.angle=0
  }
  if(!active(g)) {
    p.grace=90
    p.pressed=false
  }
  return true
}

// Preserve each port's mission state. The local environment does not travel
// with the fleet. The release sequence restores the captain's previous layer.
export function castOff(g){
  if(!active(g)) return
  const hangars=star(g).hangars??={}
  for(const field of g.helms) hangars[field.level]=field
  g.helms=[]
}

export function takeWatch(g,v){
  // Older saves may contain a multi-level ticket from before helm changes.
  // Never synthesize an entire stack of unvisited decks for such tickets.
  const depth=v.commandDepth??0
  if(!depth && (v.level!==1 || !v.owned)) return
  while(layer(g)<Math.max(1,depth)){
    const n=layer(g)+1
    const ship=vessel(g,n)
    if(n===v.level) Object.assign(ship,{id:v.owned||'duty-'+n,owned:v.owned,
      name:v.name,flag:v.flag,color:v.color,loaded:v.loaded,capacity:v.capacity})
    const field=board(g,ship)
    Object.assign(field.ship,ship,{x:0,y:0,angle:0})
  }
}
