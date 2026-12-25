// The commissioning bill pays for the four main systems. Numbered
// hardpoints follow them in modules. Empty gaps survive a JSON round trip.
const core=['frame','drive','bridge','hangar']
export function defaultModules(){ return [...core] }
export const sockets=ship=>Math.min(4,(ship.level||1)+1)

const options=[
  {kind:'mining', name:'Mining drones', benefit:'+1 local lot per watch', cost:{controller:1}, mass:.06},
  {kind:'cargo', name:'Cargo racks', benefit:'+2 lots per load', cost:{frame:1}, mass:.12},
  {kind:'refinery', name:'Mobile forge', benefit:'Refine in flight', cost:{motor:1}, mass:.18, mission:'freight'},
  {kind:'battery', name:'Twin battery', benefit:'Double fire · 440 m', cost:{motor:1,controller:1}, mass:.09},
  {kind:'hangar+', name:'Hangar extension', benefit:'Double berths', cost:{frame:2,motor:1,controller:1}, mass:.16},
  {kind:'drive+', name:'Crystal drive', benefit:'Faster thrust and turns', cost:{motor:1,gas:1,jewel:1}, mass:-.24}
]
const byKind=new Map(options.map(o=>[o.kind,o]))
export const utility=(ship,index=0)=>ship.modules?.[core.length+index]
export function inertia(ship){
  let mass=1
  for(let i=0;i<sockets(ship);i++) mass+=byKind.get(utility(ship,i))?.mass??0
  return mass
}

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

const salvage={mining:'wafer',cargo:'plate','hangar+':'plate',refinery:'coil',battery:'coil','drive+':'coil'}

export function fittings(g,craft=purchase,index=0){
  const h=helm(g)
  if(!h || !Number.isInteger(index) || index<0 || index>=sockets(h.hull)) return []
  const current=utility(h.hull,index)
  const rows=options.filter(o=>!o.mission || h.field.mission===o.mission).map(o=>{
    const price=Object.entries(o.cost).map(([key,n])=>n+' '+key).join(' + ')
    const installed=current===o.kind
    const reason=installed?'Installed':h.reason ||
      (h.hull.modules?.includes(o.kind)?'Already fitted':
        o.kind==='hangar+' && h.hull.capacity>=192?'Maximum berths':craft(g,h.star,o.cost,false))
    const label=o.name+' · '+o.benefit+(installed?'':' · '+price)
    return {kind:o.kind,label,reason}
  })
  const item=byKind.get(current)
  if(item){
    const part=salvage[current]
    const reason=h.reason || ((h.star.yard?.[part]??0)>=24?'Salvage bin full':'')
    rows.push({kind:'remove',label:'Remove '+item.name+' · Salvage 1 '+part,reason})
  }
  return rows
}

export function refit(g,kind,craft=purchase,index=0){
  const row=fittings(g,craft,index).find(o=>o.kind===kind)
  if(!row || row.reason) return row?.reason || 'Fitting unavailable'
  const {star,hull,ship}=helm(g)
  const before=utility(hull,index)
  const item=byKind.get(kind)
  let message
  if(kind==='remove'){
    // Recover one subcomponent. Never refund the full installed kit.
    const part=salvage[before]
    const yard=star.yard??={}
    yard[part]=(yard[part]??0)+1
    message=byKind.get(before).name+' removed · +1 '+part
  }else{
    const failure=craft(g,star,item.cost,true)
    if(failure) return failure
    message=item.name+' installed'
  }
  const modules=[...(hull.modules??core)]
  while(modules.length<core.length+index) modules.push(null)
  modules[core.length+index]=item?.kind??null
  // Only a change to the extension affects berths. The manifest keeps
  // its occupancy fraction. Odd half-seats always round down.
  if(before==='hangar+' || kind==='hangar+'){
    const factor=kind==='hangar+'?2:.5
    hull.capacity*=factor
    ship.capacity=hull.capacity
    for(const target of new Set([ship,hull])) if(Number.isFinite(target.loaded))
      target.loaded=Math.min(hull.capacity,Math.floor(target.loaded*factor))
  }
  hull.modules=modules
  ship.modules=[...modules]
  return hull.name+' · '+message
}
