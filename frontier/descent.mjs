import { rank, migrateName } from './classes.mjs'
import { hullProgress, inventory, shortage } from './yards.mjs'
import { stationPlan, restoreDistrict, retrofitFilter } from './station.mjs'
import { blueprint, controlPod } from './parts.mjs'
import { levelOf } from './materials.mjs'
import { foundation } from './ports.mjs'

// Only the active helm and the next bay are physical here. Higher-order
// traffic lives in the renderer. Each latch takes exactly one ship aboard.
import { makeField, bay, missionKind } from './range.mjs'

export const active=g=>g?.helms?.at(-1)
export { rank }
export const layer=g=>active(g)?.level||0
const star=g=>g.stars[g.location]
const seedAt=(g,n)=>(g.seed^Math.imul(g.location+1,1619)^Math.imul(n,104729))>>>0

// Save the hulls a pilot already commanded before flight contracts existed.
export function registerFleet(g){
  g.tug??={...controlPod(),bay:null}
  const oldProject=g.construction
  g.construction??={}
  const local=star(g)
  const old=[...(g.helms||[]),...Object.values(local.hangars||{})]
  const depth=oldProject?0:Math.max(g.voyage?.commandDepth||0,...old.map(f=>f.level))
  for(let n=1;n<=depth;n++){
    if(g.ships?.some(h=>h.level===n)) continue
    const ship=old.find(f=>f.level===n)?.ship
    const ships=g.ships??=[]
    ships.push({id:'legacy-'+n,level:n,name:ship?.name??local.name+' '+rank(n),
      capacity:ship?.capacity??48,color:g.empires[g.faction].color,owner:g.faction})
  }
  for(const s of g.stars){
    if(s.yard) inventory(g,s)
    restoreDistrict(s)
    if(!s.sortersInstalled){
      retrofitFilter(s.station)
      s.sortersInstalled=true
    }
  }
  for(const ship of g.ships||[]){
    migrateName(ship)
    ship.layout??=blueprint(ship)
    if(ship.rig && !ship.sortersInstalled){
      retrofitFilter(ship.layout)
      ship.sortersInstalled=true
    }
    ship.modules=ship.layout.map(t=>t.kind)
  }
  for(const {ship} of old){
    migrateName(ship)
    const own=g.ships?.find(h=>h.id===ship.id)
    if(own) Object.assign(ship,{layout:own.layout,modules:own.modules,capacity:own.capacity})
  }
  migrateName(g.voyage)
  if(g.voyage?.owned) g.voyage.layout??=g.ships?.find(h=>h.id===g.voyage.owned)?.layout
  // Preserve prior flight service as labour. No old counters create minerals.
  if(oldProject?.level && !oldProject.industrial){
    const y=inventory(g)
    y.crew=Math.min(3,y.crew+(oldProject.units||0))
    g.construction={industrial:true,level:oldProject.level,
      duty:!!oldProject.units,support:!!oldProject.support}
  }
}

const duty=n=>rank(n)+' · '+({
  freight:'Deliver a mine load to the exchange',
  patrol:'Escort a named shipment',
  recovery:'Recover a stranded drive core'
}[missionKind(n)])

// Services bring the crews of both decks together. Only the yard makes parts.
export function serve(g){
  const level=levelOf(g)+1, here=layer(g)
  if(level<3 || ![level-1,level-2].includes(here)) return
  if(g.construction?.level!==level) g.construction={level,industrial:true}
  g.construction[here===level-1?'duty':'support']=true
}

export function clearance(g,level){
  if(level<=2 || level<=levelOf(g)) return ''
  const c=g.construction?.level===level?g.construction:{}
  return foundation(g,level) || (!c.duty?duty(level-1):!c.support?duty(level-2):'')
}

export function projectView(g){
  const s=star(g), y=s.yard, top=levelOf(g)
  const level=y?.job?.level||top+1, name=rank(level)
  const requires=clearance(g,level)
  const service=g.construction?.level===level?g.construction:{}
  const line=level>=3?[!service.duty&&duty(level-1),!service.support&&duty(level-2)].filter(Boolean).join(' · '):''
  const starter=level===1 && !top && !g.address && !s.id && (!y?.job || y.job.starter)
  const info=y?.job?hullProgress(y):null
  const need=info?shortage(g,s):starter?'ferrite':''
  const label=starter?'Carrier · 0/1 ferrite':info?name+' · '+info.fitted+'/'+info.total+' fitted':name+' · Order at yard'
  const hint=starter?'Tow ferrite to Prospect to replace the last frame.':
    !info?'X · Design a ship at the orbital yard in '+s.name+'.':
    need?'Deliver '+need+' to '+s.name+'.':requires||'All materials secured · Assembly in progress'
  return {level,label,name,need,hint,line,requires,progress:info?.progress??(starter?6/7:0)}
}

function vessel(g,n) {
  const local=star(g), own=g.ships?.findLast(h=>h.level===n)
  const rig=!!own?.rig
  const waiting=local.hangars?.[n]?.ship
  if(waiting && (!own || own.id===waiting.id)){
    const {level,id,owned,name,flag,color,capacity,loaded}=waiting
    const label={name}
    migrateName(label)
    return {rig,level,id,owned,name:label.name,flag,color,capacity:own?.capacity??capacity,loaded,modules:own?.modules??waiting.modules,layout:own?.layout??waiting.layout}
  }
  const flag=own?.owner??local.owner
  const capacity=own?.capacity??(n===1?48:96)
  return {rig,level:n,id:own?.id??'duty-'+n,owned:own?.id,
    name:own?.name??local.name+' '+rank(n),flag,color:g.empires[flag].color,
    capacity,modules:own?.modules,layout:own?.layout,loaded:Math.round(capacity*.65)}
}

// The tug flies in the local frame of its parent dock.
export function dock(g) {
  const field=active(g), level=layer(g)+1
  const point=field?bay(field):{x:230,y:star(g).yard?.job?128:-122}
  const ship=vessel(g,level)
  if(!ship.owned) {
    ship.building=true
    const y=star(g).yard
    if(level===1 && !g.address && !g.location && (!y?.job || y.job.starter)){
      ship.rig=true
      ship.layout=stationPlan(star(g))
    }else if(y?.job?.level===level) ship.layout=y.job.layout
    ship.progress=y?.job?.level===level?hullProgress(y).progress:level===1&&!g.address&&!g.location?6/7:0
  }
  if(ship.rig && !field) return {...ship,x:0,y:0,angle:0,r:245,kind:'dock'}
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
    field.ship.name=ship.name
    field.ship.layout=ship.layout
    field.ship.modules=ship.modules
    field.ship.capacity=ship.capacity
    field.ship.loaded=Math.min(field.ship.loaded,ship.capacity)
  }
  field.ship.rig=ship.rig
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
  if(b.rig) g.rigFlown=true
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
    if(n===v.level) Object.assign(ship,{rig:!!v.owned && !!g.ships?.find(h=>h.id===v.owned)?.rig,id:v.owned||'duty-'+n,owned:v.owned,
      layout:v.layout??ship.layout,modules:v.modules??ship.modules,name:v.name,flag:v.flag,color:v.color,loaded:v.loaded,capacity:v.capacity})
    const field=board(g,ship)
    Object.assign(field.ship,ship,{x:0,y:0,angle:0})
  }
}
