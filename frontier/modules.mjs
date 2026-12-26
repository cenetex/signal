import { isTool, missingTools, blueprint, components, stationComponents, tugComponents, tugPerformance, checkLayout, billOf, copyLayout, performanceOf } from './parts.mjs'
import { stationPlan, count } from './station.mjs'
import { factoryStatus } from './factory.mjs'
import { craft, unload } from './yards.mjs'

export { blueprint, components, stationComponents, tugComponents, tugPerformance }

function helm(g,extension){
  const field=g.helms?.at(-1), ship=field?.ship
  const hull=ship?.id && g.ships?.find(h=>h.id===ship.id)
  if(!hull) return {reason:'Board your own ship'}
  // A single exterior addition never moves a fitted part or shrinks a
  // loaded hold. Only full rebuilds require the exchange and empty cargo.
  if(extension?.length===hull.layout?.length+1 && hull.layout.every(({kind,x,y},i)=>
    extension[i]?.kind===kind && extension[i].x===x && extension[i].y===y))
    return {ship,hull,reason:''}
  const port=field.ports?.[0]
  const away=port && Math.hypot(ship.x-port.x,ship.y-port.y)>port.r+245
  return {ship,hull,reason:away?'Return to exchange':field.cargo?'Unload first':''}
}

// Orders can wait for deliveries. Rebuilding at the exchange requires all
// new pieces now. The yard never credits salvage before the work is paid.
export function assess(g,layout,order=null,append=false){
  const s=g.stars[g.location], station=order==='station'
  const current=g.helms?.at(-1)?.ship
  if(!order && current?.rig) return assess(g,layout,'station')
  const {hull,reason}=order?{}:helm(g,append?layout:null)
  const tug=order==='tug'
  let error=checkLayout(layout,tug?'tug':station)
  if(!error && station){
    // Before the first repair the yard must still be able to make its
    // own replacement frame. After launch the pilot can strip it down.
    if(!s.rigId && !current?.rig) error=factoryStatus(layout)
    else if(layout.some(p=>p.kind==='workshop')) error=factoryStatus(layout)
    if(!error && s.yard?.job && !layout.some(p=>p.kind==='slipway')) error='Finish the hull first'
  }
  const stats={cost:{},limit:35,reason:error,capacity:0,thrust:0,turn:0}
  if(!Array.isArray(layout)||layout.length>35||layout.some(t=>
    !(tug?tugComponents:station?stationComponents:components).some(c=>c.kind===t?.kind))) return stats
  Object.assign(stats,tug?tugPerformance(layout):performanceOf(copyLayout(layout)))
  if(station){
    for(const key of ['drill','workshop','slipway']) stats[key+'s']=count({station:layout},key)
  }
  const previous=tug?g.tug.layout:station?(current?.rig?current.layout:stationPlan(s)):hull?blueprint(hull):[]
  if(tug && !error){
    // Move installed tools freely, but never strand a tow by removing one.
    const removed=missingTools(layout).find(t=>previous.some(p=>p.kind===t.kind))
    if(removed) error='Keep the '+removed.name.toLowerCase()
    if(!g.tug.kit && layout.some(p=>isTool(p.kind))) error='Tools built into control'
  }
  const bill=billOf(layout,order?.level??hull?.level,previous)
  const kitOnly=tug && append && isTool(layout.at(-1)?.kind) && layout.length===previous.length+1 &&
    previous.every((p,i)=>p===layout[i])
  const failure=error || (g.voyage?'Finish passage first':kitOnly?'':!s.pop?'No port':reason) ||
    (tug && (bill.cost.frame||0)>(s.yard?.frame||0)?'Press a frame first':
      order&&!station&&!tug?order.reason:craft(g,s,bill.cost,false))
  return {...stats,...bill,reason:failure||''}
}

export function commitLayout(g,layout,target=null,append=false){
  const current=g.helms?.at(-1)?.ship
  if(target===null && current?.rig) target='station'
  if(target!==null && target!=='station' && target!=='tug') return 'Unknown build site'
  const s=g.stars[g.location]
  const {reason,cost,salvage,capacity}=assess(g,layout,target,append)
  if(reason) return reason
  const failure=Object.keys(cost).length && craft(g,s,cost)
  if(failure) return failure
  for(const [key,n] of Object.entries(salvage)) unload(g,s,key,n)
  if(target==='tug'){
    g.tug.layout=copyLayout(layout)
    if(layout.some(p=>p.kind!=='bridge' && !isTool(p.kind))) g.tug.refitted=true
    return 'Tug refitted'
  }
  const station=target==='station'
  const id=current?.rig?current.id:s.rigId
  const hull=station?g.ships?.find(h=>h.id===id):helm(g).hull
  if(station){
    const base=hull?(g.archive?.['']??g).stars.find(port=>port.rigId===id):s
    if(base){
      base.station=copyLayout(layout)
      // An archived region is cached by identity when saving.
      if(g.archive?.[''] && hull) g.archive['']={...g.archive['']}
    }
    delete s.flow
  }
  const fields=[...(g.helms||[]),...Object.values(s.hangars||{})]
  for(const field of fields) if(field.ship.id===hull?.id && !layout.some(p=>p.kind==='anchor')){
    field.ship.anchored=false
    field.anchorRock=null
  }
  for(const vessel of hull?[hull,...fields.map(f=>f.ship).filter(p=>p.id===hull.id)]:[]){
    vessel.layout=copyLayout(layout)
    vessel.modules=layout.map(p=>p.kind)
    vessel.capacity=capacity
    if(Number.isFinite(vessel.loaded)) vessel.loaded=Math.min(capacity,vessel.loaded)
  }
  if(station) return s.name+' · Station rebuilt'
  return hull.name+' · Rebuilt · '+layout.length+' parts'
}
