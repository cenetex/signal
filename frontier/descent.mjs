// Only the active helm and the next bay are physical here. Higher-order
// traffic lives in the renderer. Each latch takes exactly one ship aboard.
import { makeField, bay } from './range.mjs'

export const active=g=>g?.helms?.at(-1)
export const rank=n=>['Tug','Carrier','Warship','Citadel','Ark','Crownship'][n] || 'Tier '+n
export const layer=g=>active(g)?.level||0
const star=g=>g.stars[g.location]
const seedAt=(g,n)=>(g.seed^Math.imul(g.location+1,1619)^Math.imul(n,104729))>>>0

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
  return {...vessel(g,level),...point,angle:0,r:field?120:150,kind:'dock'}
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
  if(g.voyage || p.tow || p.respawn || p.beam || !inReach(p,dock(g))) return false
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
  if(!depth && v.level!==1) return
  while(layer(g)<Math.max(1,depth)){
    const n=layer(g)+1
    const ship=vessel(g,n)
    if(n===v.level) Object.assign(ship,{id:v.owned||'duty-'+n,owned:v.owned,
      name:v.name,flag:v.flag,color:v.color,loaded:v.loaded,capacity:v.capacity})
    const field=board(g,ship)
    Object.assign(field.ship,ship,{x:0,y:0,angle:0})
  }
}
