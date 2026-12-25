import { advanceYards, deposit, inventory, supplyYard, startProject, finishYard, shortage, craft, producePart } from './yards.mjs'
import { clearance, serve } from './descent.mjs'
import { establish } from './ports.mjs'
import { depot, extract, raw, parts, refined, levelOf } from './materials.mjs'
import { protect, miss, stepRoutes } from './convoys.mjs'
import { deed } from './society.mjs'

// A completed slipway in a distant port uses that port's network. Its
// launches never borrow the player's current anchorage or nearby trade.
const launch=g=>(s,level)=>{
  const local=s.id===g.location?g:{...g,location:s.id}
  if(clearance(local,level)) return false
  if(level>levelOf(g)) g.construction={industrial:true}
  establish(local,level)
  s.development=Math.min(3,s.development+1)
  s.escort=Math.max(3,s.escort)
  return true
}

export function automate(g,mode){
  const s=g.stars[g.location]
  if(!s.pop || !levelOf(g) || g.voyage) return 'Need a carrier and a settled port.'
  if(mode==='install' && !s.feeder){
    const error=craft(g,s,{frame:1,motor:1,controller:1})
    if(error) return error
    s.feeder=true
    s.output='yard'
    return s.name+' · Local shuttle online'
  }
  if(!s.feeder || !['yard','off',...parts].includes(mode)) return 'No shuttle order'
  s.output=mode
  return mode==='off'?'Shuttle paused':s.name+' · Deliver to '+mode
}

// A local shuttle moves a real mine lot into the yard. A specialist line
// builds only to available bin space. The captain can export finished parts.
function workshop(g,s){
  if(!s.pop || !s.feeder || s.output==='off' || s.shiftAt===g.turn) return
  s.shiftAt=g.turn
  const mine=depot(s), y=inventory(g,s)
  const product=parts.includes(s.output)?s.output:null
  const demand=product?{frame:['ferrite'],motor:['ferrite','copper'],controller:['copper','silica']}[product]:
    [shortage(g,s),...raw]
  const key=demand.find(k=>k && mine[k]>0 && y[k]<24 && (!product || y[k]<1))
  if(key && deposit(g,s,key)) mine[key]--
  s.blocked=product?producePart(g,s,product):''
}

export function industry(g){
  for(const s of g.stars){
    extract(g,s)
    if(s.overflow) for(const [key,n] of Object.entries(s.overflow)){
      s.overflow[key]-=deposit(g,s,key,n)
      if(!s.overflow[key]) delete s.overflow[key]
    }
  }
  const traffic=stepRoutes(g)
  for(const s of g.stars) workshop(g,s)
  const yard=advanceYards(g,launch(g))
  return yard || traffic
}

export function collect(g,p){
  let credits=0
  for(const line of g.routes||[]){
    if(line.proceeds && (line.from===g.location || line.to===g.location)){
      credits+=line.proceeds
      line.proceeds=0
    }
  }
  p.credits+=credits
  const launched=finishYard(g,g.stars[g.location],launch(g))
  return [launched,credits?'Freight +'+credits+' CR':''].filter(Boolean).join(' · ')
}

export function deliver(g,kind,amount=1,key='ferrite'){
  if(kind==='ore' && !levelOf(g) && !g.location && !g.address) startProject(g,1)
  return supplyYard(g,kind,amount,key,launch(g))
}

export function resolveWork(g,p,work){
  if(work.missedId) return miss(g,work.missedId)
  const s=g.stars[g.location]
  if(work.protectedId){
    const name=protect(g,work.protectedId)
    if(!name) return ''
    p.credits+=18
    deed(g,'rescue')
    serve(g)
    deliver(g,'rescue')
    return [name+' · +18 CR',collect(g,p)].filter(Boolean).join(' · ')
  }
  if(work.ore){
    const key=work.mineral||'ferrite'
    const output=work.refined && refined[key]
    const n=output?2:1
    const y=inventory(g,s)
    const count=Math.max(0,Math.min(work.ore,Math.floor((24-y[output||key])/n)))
    if(work.ore>count) depot(s)[key]+=work.ore-count
    if(!count) return 'Bins full · Shipment returned to mine'
    p.credits+=count*(output?9:5)
    deed(g,'ore')
    serve(g)
    const result=deliver(g,'ore',count*n,output||key)
    return [count+' '+key+' delivered',result].filter(Boolean).join(' · ')
  }
  if(work.units){
    // The jewel comes out of the recovered drive. The core itself cannot
    // also be offered as dragon tribute.
    p.credits+=work.credits||0
    deed(g,'rescue')
    serve(g)
    deliver(g,'rescue')
    const jewel=levelOf(g)>=3 && deposit(g,s,'jewel')
    return [work.text,jewel?'Recovered 1 jewel':'',collect(g,p)].filter(Boolean).join(' · ')
  }
  return work.text
}
