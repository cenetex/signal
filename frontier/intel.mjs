// The chart is the pilot's notebook. The simulation keeps running out of sight.
import { scale } from './scales.mjs'
import { WATCH } from './passage.mjs'

function page(g,level) {
  const key=level+':'+g.address.slice(level-1)
  g.intel??={}
  return g.intel[key]??={reports:{},sales:{}}
}

const age=(g,r)=>Math.floor((g.clock-r.at)/WATCH)
const hint=s=>s.patrol?'Escort reported':s.danger>=60?'Raiders reported':'No escort seen'

// Reporting a port reveals its departures, never the links between two leads.
function record(g,chart,s,source,firsthand) {
  const {reports}=page(g,chart.level)
  const {id,owner,patrol,danger,ships,stock,pop,type,color,relic,specialty}=s
  reports[id]={known:2,at:g.clock,source,firsthand,owner,patrol,danger,ships,stock,pop,type,color,relic,specialty}
  for(const dest of s.links) {
    const other=chart.stars[dest]
    if(!reports[dest]) reports[dest]={known:1,at:g.clock,
      source:(s.captain||chart.scaleName)+' · '+s.name,hint:hint(other)}
  }
}

// Sample the origin at cast-off. Opening wider charts cannot mint surveys.
export function survey(g,level) {
  const chart=scale(g,level)
  record(g,chart,chart.stars[chart.location],'Your survey',true)
}

export function notebook(g,level) {
  const chart=scale(g,level)
  const home=chart.stars[chart.location]
  const {reports}=page(g,level)
  record(g,chart,home,'Your survey',true)
  const stars=chart.stars.map(s=>{
    const {id,name,x,y}=s, report=reports[id]
    if(!report) return {id,known:0,links:[]}
    const links=s.links.filter(i=>reports[i] && (report.known===2 || reports[i].known===2))
    if(s===home) return {...s,known:2,links}
    const elapsed=age(g,report)
    const item={id,name,x,y,links,owner:-1,...report,age:elapsed,stale:elapsed>=4}
    // Region classifications are chart labels, independent of survey age.
    if(level>1 && item.known===2) item.type=s.type
    if(item.source?.startsWith('Tier ')) item.source=item.source.replace(/^Tier [0-9]+ vessels/,chart.scaleName)
    return item
  })
  const fleets=chart.fleets.filter(f=>f.to===home.id && stars[f.from].known===2)
  const log=chart.log.filter(item=>item.star===home.id || item.star===null)
  return {stars,empires:g.empires,location:home.id,level,fleets,log,dragon:g.dragon,root:g.root,
    faction:g.faction,leader:g.leader,areaName:chart.areaName,scaleName:chart.scaleName,passengerName:chart.passengerName}
}

// Buyers share a ledger across their flag. A change of colours is breaking news.
// Only a direct sailing can bring a fresh copy back from the far port.
export function market(g,level) {
  if(g.voyage) return []
  const chart=scale(g,level), home=chart.stars[chart.location]
  const {reports,sales}=page(g,level)
  const orders=[]
  for(const [key,r] of Object.entries(reports)) {
    const id=Number(key), elapsed=age(g,r)
    if(id===home.id) continue
    if((r.known===1 || elapsed>=4) && home.links.includes(id))
      orders.push({kind:'buy',id,price:5})
    if(!r.firsthand || elapsed>=6 || r.owner===home.owner) continue
    const paid=sales[id+':'+home.owner]
    if(paid && (paid.at>=r.at || (paid.owner===r.owner && r.at-paid.at<6*WATCH))) continue
    const premium=(r.relic?4:0)+(r.danger>=60?6:0)+(paid && paid.owner!==r.owner?5:0)
    orders.push({kind:'sell',id,price:12-2*elapsed+premium})
  }
  return orders
}

export function exchange(g,pilot,level,kind,id) {
  const order=market(g,level).find(o=>o.kind===kind && o.id===id)
  if(!order) return 'No longer available.'
  const chart=scale(g,level), home=chart.stars[chart.location], target=chart.stars[id]
  const buyer=g.empires[home.owner], price=order.price
  if(kind==='buy') {
    if(pilot.credits<price) return 'Insufficient credits.'
    pilot.credits-=price
    record(g,chart,target,buyer.name+' · '+home.name,false)
    return target.name+' surveyed · −'+price+' CR'
  }
  const {reports,sales}=page(g,level)
  const {at,owner}=reports[id]
  sales[id+':'+home.owner]={at,owner}
  pilot.credits+=price
  if(buyer.tech<3) buyer.science+=2
  return buyer.name+' bought a copy of '+target.name+' · +'+price+' CR'
}
