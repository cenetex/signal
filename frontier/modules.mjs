import { blueprint, components, stationComponents, checkLayout, billOf, copyLayout, performanceOf } from './parts.mjs'
import { stationPlan, count } from './station.mjs'
import { craft, unload } from './yards.mjs'

export { blueprint, components, stationComponents }

function helm(g){
  const field=g.helms?.at(-1), ship=field?.ship
  const hull=ship?.id && g.ships?.find(h=>h.id===ship.id)
  if(!hull) return {reason:'Board your own ship'}
  const port=field.ports?.[0]
  const away=port && Math.hypot(ship.x-port.x,ship.y-port.y)>port.r+245
  return {ship,hull,reason:away?'Return to exchange':field.cargo?'Unload first':''}
}

// Orders can wait for deliveries. Rebuilding at the exchange requires all
// new pieces now. The yard never credits salvage before the work is paid.
export function assess(g,layout,order=null){
  const s=g.stars[g.location], station=order==='station'
  const {hull,reason}=order?{}:helm(g)
  const error=checkLayout(layout,station)
  const stats={cost:{},limit:35,reason:error,capacity:0,thrust:0,turn:0}
  if(!Array.isArray(layout)||layout.length>35||layout.some(t=>
    !(station?stationComponents:components).some(c=>c.kind===t?.kind))) return stats
  if(station){
    for(const key of ['drill','workshop','slipway']) stats[key+'s']=count({station:layout},key)
  }else Object.assign(stats,performanceOf(copyLayout(layout)))
  const previous=station?stationPlan(s):hull?blueprint(hull):[]
  const bill=billOf(layout,order?.level??hull?.level,previous)
  const failure=error || (g.voyage?'Finish passage first':!s.pop?'No port':reason) ||
    (order&&!station?order.reason:craft(g,s,bill.cost,false))
  return {...stats,...bill,reason:failure||''}
}

export function commitLayout(g,layout,target=null){
  if(target!==null && target!=='station') return 'Unknown build site'
  const s=g.stars[g.location]
  const {reason,cost,salvage,capacity}=assess(g,layout,target)
  if(reason) return reason
  const failure=craft(g,s,cost)
  if(failure) return failure
  for(const [key,n] of Object.entries(salvage)) unload(g,s,key,n)
  if(target==='station'){
    s.station=copyLayout(layout)
    return s.name+' · Station rebuilt'
  }
  const {hull,ship}=helm(g)
  for(const vessel of [hull,ship]){
    vessel.layout=copyLayout(layout)
    vessel.modules=layout.map(p=>p.kind)
    vessel.capacity=capacity
    if(Number.isFinite(vessel.loaded)) vessel.loaded=Math.min(capacity,vessel.loaded)
  }
  return hull.name+' · Rebuilt · '+layout.length+' parts'
}
