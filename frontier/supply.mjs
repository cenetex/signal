// One build order reserves real finished parts. Foundry tools come from
// the same two output cradles that the pilot emptied at launch.
import { feed, processing } from './factory.mjs'
import { craft, inventory } from './yards.mjs'
import { queueMine, advanceFreight } from './sim.mjs'

const orders=[
  {ore:'copper',frames:1,controllers:0,recipe:'1 frame + 1 copper winding'},
  {ore:'silica',frames:1,controllers:1,recipe:'1 frame + 1 controller'},
  {ore:'ferrite',frames:2,controllers:2,recipe:'2 frames + 2 controllers'}
]

export function minePlan(g,w){
  const order=orders[w.stage]
  if(!w.line?.industrial || !order || g.address || g.location || g.voyage) return null
  const s=g.stars[0], y=s.yard
  const {frames,controllers}=order
  const site=w.stations[w.stage+1]
  const plan={...order,site,cost:controllers?{frame:frames,controller:controllers}:{frame:frames,coil:1}}
  if(w.line.order) return {...plan,reason:'In production'}
  if(!s.pop) return {...plan,reason:'Prospect offline'}
  if(y?.job) return {...plan,reason:'Shipyard busy'}
  const boards=Math.max(0,controllers-(y?.controller||0))
  const copper=controllers?boards:1
  // Only processed stock can be fitted. The press and smelter run on
  // their own clock, so raw ore in the bin gives a different hint.
  let mineral='',reason=''
  if((y?.frame||0)<frames){
    if(y?.ferrite || y?.plate>=2 || processing(s,'ferrite') || processing(s,'plate')) reason='Pressing a frame'
    else mineral='ferrite'
  }else if((y.coil||0)<copper){
    if(y.copper || processing(s,'copper')) reason='Winding copper'
    else mineral='copper'
  }else if((y.wafer||0)<boards){
    if(y.silica || processing(s,'silica')) reason='Cutting wafers'
    else mineral='silica'
  }else if(g.tug.bay?.lines.some(l=>!l.stock)) reason='Assembling mining tools'
  return {...plan,reason,mineral,ready:!mineral && !reason}
}

export function commissionMine(g,w,p){
  const plan=minePlan(g,w)
  if(!plan?.ready) return false
  // Recheck before spending. Both the yard and the saved order are
  // committed synchronously, including when a pickup is already out.
  const s=g.stars[0]
  if(craft(g,s,plan.cost,false) || !queueMine(w,p)) return false
  craft(g,s,plan.cost)
  for(const line of g.tug.bay?.lines||[]) line.stock--
  return true
}

// Use the same overflow queue as pilot deliveries if a bin fills in flight.
export function runSupply(g,w){
  const s=g.stars[0]
  const line=w.line
  let bins=s.yard
  if(line.phase==='waiting' && line.ticks>=299 && s.infeed?.length){
    bins={...bins}
    for(const lot of s.infeed) bins[lot.input]++
  }
  return advanceFreight(w,bins,key=>{
    inventory(g,s)
    if(!feed(s,key,{...line.origin,r:10,angle:0,id:'load-'+line.loads})){
      s.overflow??={}
      s.overflow[key]=(s.overflow[key]||0)+1
    }
  })
}
