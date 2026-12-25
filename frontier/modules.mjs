// Each ship has one utility socket. The four standard systems are part of
// the commissioning bill. Fittings use loose parts from the local yard.
const core=['frame','drive','bridge','hangar']
export function defaultModules(){ return [...core] }

const options=[
  {kind:'mining', name:'Mining drones', benefit:'+1 local lot per watch', cost:{controller:1}, mass:.06},
  {kind:'cargo', name:'Cargo racks', benefit:'+2 lots per load', cost:{frame:1}, mass:.12, mission:'freight'},
  {kind:'refinery', name:'Mobile forge', benefit:'Refine in flight', cost:{motor:1}, mass:.18, mission:'freight'},
  {kind:'battery', name:'Twin battery', benefit:'Double fire · 440 m', cost:{motor:1,controller:1}, mass:.09, mission:'patrol'},
  {kind:'drive+', name:'Crystal drive', benefit:'Faster thrust and turns', cost:{motor:1,gas:1,jewel:1}, mass:-.24}
]
const byKind=new Map(options.map(o=>[o.kind,o]))
export const utility=ship=>ship.modules?.[core.length]
export const inertia=ship=>1+(byKind.get(utility(ship))?.mass??0)

function purchase(g,s,cost,pay){
  const parts=Object.entries(cost)
  for(const [key,n] of parts) if((s.yard?.[key]??0)<n) return 'Need '+key
  if(pay) for(const [key,n] of parts) s.yard[key]-=n
  return ''
}

function helm(g){
  const field=g.helms?.at(-1), ship=field?.ship
  const hull=ship?.id && g.ships?.find(h=>h.id===ship.id)
  if(!hull || g.voyage) return
  const star=g.stars[g.location], port=field.ports?.[0]
  const away=port && Math.hypot(ship.x-port.x,ship.y-port.y)>port.r+245
  const reason=!star.pop?'No port':away?'Return to exchange':field.cargo?'Unload first':''
  return {field,ship,hull,star,reason}
}

export function fittings(g,craft=purchase){
  const h=helm(g)
  if(!h) return []
  const current=utility(h.hull)
  return options.filter(o=>!o.mission || h.field.mission===o.mission).map(o=>{
    const price=Object.entries(o.cost).map(([key,n])=>n+' '+key).join(' + ')
    const installed=current===o.kind
    const reason=installed?'Installed':h.reason || craft(g,h.star,o.cost,false)
    const label=o.name+' · '+o.benefit+(installed?'':' · '+price)
    return {kind:o.kind,label,reason}
  })
}

export function refit(g,kind,craft=purchase){
  const row=fittings(g,craft).find(o=>o.kind===kind)
  if(!row || row.reason) return row?.reason || 'Fitting unavailable'
  const {star,hull,ship}=helm(g)
  const item=byKind.get(kind)
  const failure=craft(g,star,item.cost,true)
  if(failure) return failure
  // A replacement consumes a fresh kit. Never sell a mounted part back
  // to the bin or keep its effect on a second ship.
  hull.modules=[...core,kind]
  ship.modules=[...hull.modules]
  return hull.name+' · '+item.name+' installed'
}
