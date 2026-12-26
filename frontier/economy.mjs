import { stepFactory, factoryStatus, feed } from './factory.mjs'
import { count, stationPlan } from './station.mjs'
import { advanceYards, deposit, unload, inventory, supplyYard, startProject, finishYard, shortage, craft, producePart } from './yards.mjs'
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

export function pickup(g){
  const s=g.stars[g.location], mine=depot(s)
  const fits=k=>mine[k] && (s.yard?.[k]||0)<24
  const preferred=s.pickup||shortage(g,s)
  return fits(preferred)?preferred:raw.filter(fits)
    .sort((a,b)=>(s.yard?.[a]||0)-(s.yard?.[b]||0))[0]||''
}

export function automate(g,mode){
  const s=g.stars[g.location]
  if(!s.pop || !levelOf(g) || g.voyage) return 'Need a carrier and a settled port.'
  if(mode==='auto' || raw.includes(mode)){
    s.pickup=mode==='auto'?'':mode
    return 'Preferred mine load · '+mode
  }
  if((mode==='install'||mode==='mine') && !s.feeder){
    // A remote mine can bootstrap its own first shuttle. Never mix two
    // locations in a recipe or withdraw anything on a rejected order.
    const bill={frame:1,motor:1,controller:1}
    if(mode==='mine'){
      const mine=depot(s)
      const bench={yard:{...mine}}
      const error=craft(g,bench,bill)
      if(error) return error
      for(const k of raw) mine[k]=bench.yard[k]
      // Three plates and one wafer went into the kit. Keep the offcuts.
      for(const k of ['plate','wafer']) if(bench.yard[k]) unload(g,s,k,bench.yard[k])
    }else{
      const error=craft(g,s,bill)
      if(error) return error
    }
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
  if(!s.pop || !s.ships || !s.feeder || s.output==='off' || s.shiftAt===g.turn) return
  s.shiftAt=g.turn
  const mine=depot(s), y=inventory(g,s)
  const product=parts.includes(s.output)?s.output:null
  // Every bay takes one shuttle trip. Recheck demand as each lot lands.
  const bays=count(s,'workshop')
  for(let i=0;i<bays;i++){
    if(product && y[product]>=24){
      s.blocked=producePart(g,s,product)
      break
    }
    const demand=product?{frame:['ferrite'],motor:['ferrite','copper'],controller:['copper','silica']}[product]:
      [shortage(g,s),...raw.slice().sort((a,b)=>y[a]-y[b])]
    const key=demand.find(k=>k && mine[k]>0 && y[k]<24 && (!product || y[k]<1))
    if(key && deposit(g,s,key)) mine[key]--
    s.blocked=product?producePart(g,s,product):''
  }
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

// The flight deck hands off the actual tow, including its position.
// Gas and gems need no crushing. Unsettled ports have no powered intake.
export function receiveTow(g,event){
  const s=g.stars[g.location], key=event.mineral
  if(!s.pop || !['ferrite','copper','silica'].includes(key)) return deliver(g,'ore',1,key)
  if(!levelOf(g) && !g.location && !g.address) startProject(g,1)
  inventory(g,s)
  if(!feed(s,key,{...event.source,towed:true})){
    s.overflow??={}
    s.overflow[key]=(s.overflow[key]||0)+1
    return 'Hopper full · Load in reserve'
  }
  runWorks(g)
  return ''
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
    return [count+' '+key+' · +'+count*(output?9:5)+' CR',result].filter(Boolean).join(' · ')
  }
  if(work.units){
    // The jewel comes out of the recovered drive. The core itself cannot
    // also be offered as dragon tribute.
    p.credits+=work.credits||0
    deed(g,'rescue')
    serve(g)
    deliver(g,'rescue')
    const jewel=levelOf(g)>=3 && unload(g,s,'jewel')
    return [work.text,jewel?'Recovered 1 jewel':'',collect(g,p)].filter(Boolean).join(' · ')
  }
  return work.text
}

// The rig draws a finite seam while moored. Only the local field owns
// the rock, even when the pilot surfaces into the tug.
export function runWorks(g){
  const s=g.stars[g.location]
  if(!s.pop || g.voyage) return
  const field=g.helms?.at(-1)??s.hangars?.[1]
  const ship=field?.ship
  if(ship?.anchored && ship.modules?.includes('drill')){
    const rock=field.rocks.find(a=>a.id===field.anchorRock?.id)
    if(rock){
      rock.ore??=Math.max(3,Math.floor(rock.r/8))
      const drills=ship.modules.filter(k=>k==='drill').length
      if(rock.ore && g.clock>=(field.nextCut??0)){
        if(feed(s,'ferrite')) rock.ore--
        field.nextCut=g.clock+Math.ceil(360/drills)
      }
    }
  }
  if(!s.yard || (!s.infeed?.length && !s.flow && g.clock%10)) return
  if(g.clock<s.flow?.end) return
  inventory(g,s)
  // A fitted mobile line takes precedence over the local works.
  const mobile=ship?.modules?.includes('workshop') && !factoryStatus(ship.layout)
  const layout=mobile||ship?.rig?ship.layout:stationPlan(s)
  return stepFactory(s,layout,g.clock,flow=>{
    if(s.yard.job && (!s.yard.job.starter || flow.kind==='frame'))
      supplyYard(g,'build',1,flow.kind,launch(g))
  })
}
