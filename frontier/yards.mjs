import { factoryStatus } from './factory.mjs'
import { rank } from './classes.mjs'
import { blueprint, billOf, copyLayout, performanceOf, checkLayout } from './parts.mjs'
import { count, stationPlan } from './station.mjs'

// A port owns all loose stock. Fitted parts travel with its one hull in the
// slipway. Both pilot deliveries and automated watches use these recipes.
const parts=['frame','motor','controller']
const fitting=[...parts,'gas','jewel']
const ore=['ferrite','copper','silica']
const products=['plate','coil','wafer']
const goods=[...ore,...products,...fitting]
const recipes={frame:{plate:2},motor:{plate:1,coil:1},controller:{coil:1,wafer:1}}
const bin=24
const home=g=>g.stars[g.location]
function rate(g,s){
  const yards=count(s,'slipway')
  const ship=s===home(g) && !g.voyage && g.helms?.at(-1)?.ship
  const extra=ship && ship.id!==s.rigId?ship.modules?.filter(k=>k==='slipway').length||0:0
  return yards+extra?yards+extra+s.development+Number(g.empires[s.owner].tech>=2)+Number(!!s.citadel):0
}
const kindFor=n=>n===1?'carrier':n===2?'warship':'tier-'+n
const nextLevel=g=>1+(g.ships||[]).reduce((n,s)=>Math.max(n,s.level),0)
const derelict=(g,s)=>!g.address && s.id===0 && !g.ships?.length
const installed={frame:2,motor:2,controller:2}
const empty=()=>({frame:0,motor:0,controller:0,gas:0,jewel:0})

// The chart and both flight views sample the same order every frame.
// A job's design is immutable. Only its fitted counts change on a shift.
const plans=new WeakMap()
function project(job){
  if(!plans.has(job)) plans.set(job,plan(job.kind,job.layout))
  return plans.get(job)
}

function plan(kind,layout){
  const level=kind==='carrier'||kind==='liner'?1:kind==='warship'?2:Number(kind.slice(5))
  layout??=blueprint({capacity:kind==='liner'||level>2?96:48})
  return {kind,level,name:kind==='liner'?'Liner':rank(level),layout,
    capacity:performanceOf(layout).capacity,bill:{...empty(),...billOf(layout,level).cost}}
}

// Old sections already represent two plates. Move them into frames once,
// preserving ore, raw plates, owner and in-progress shifts across upgrades.
function normalize(y={}){
  if(y.version===2) return y
  const old=y.job
  const yard={version:2,crew:y.crew??0,job:null}
  for(const k of goods) yard[k]=y[k]??0
  yard.ferrite+=y.ore??0
  yard.plate+=y.plates??0
  yard.frame+=(y.sections??0)+(old?.fitted??0)
  if(old) yard.job={...old,level:plan(old.kind).level,starter:false,fitted:empty()}
  return yard
}

export function inventory(g,s=home(g)){
  return s.yard=normalize(s.yard)
}

export function deposit(g,s,key,count=1){
  if(!goods.includes(key) || !Number.isSafeInteger(count) || count<1) return 0
  const y=inventory(g,s)
  const accepted=Math.max(0,Math.min(bin-y[key],count))
  y[key]+=accepted
  return accepted
}

// An arriving tow or captured manifest cannot vanish into a full bin.
// Queued lots wait outside the active bins until a watch frees space.
export function unload(g,s,key,count=1){
  const accepted=deposit(g,s,key,count)
  if(accepted<count && goods.includes(key) && Number.isSafeInteger(count)){
    s.overflow??={}
    s.overflow[key]=(s.overflow[key]||0)+count-accepted
  }
  return accepted
}

export function receiveFreight(g,count,key='ferrite'){
  return deposit(g,home(g),key,count)
}

function needs(y,bill){
  const want={plate:0,coil:0,wafer:0}
  for(const k of parts){
    const count=Math.max(0,(bill[k]||0)-y[k])
    for(const [input,n] of Object.entries(recipes[k])) want[input]+=count*n
  }
  return want
}

// Fit a module using finished stock first. Check all ingredients on a copy
// before spending anything. Refining odd quantities leaves the spare part.
export function craft(g,s,cost,pay=true){
  const y={...normalize(s.yard)}
  for(const [key,count] of Object.entries(cost)){
    if(!goods.includes(key) || !Number.isSafeInteger(count) || count<1) return 'Invalid fitting'
    y[key]-=count
  }
  for(const k of parts) if(y[k]<0){
    for(const [input,n] of Object.entries(recipes[k])) y[input]+=n*y[k]
    y[k]=0
  }
  for(const [i,k] of products.entries()) if(y[k]<0){
    const lots=Math.ceil(-y[k]/2)
    y[ore[i]]-=lots
    y[k]+=lots*2
  }
  for(const k of [...ore,'gas','jewel']) if(y[k]<0) return 'Need '+(-y[k])+' '+k
  if(pay){
    Object.assign(inventory(g,s),y)
    reconcile(s,y)
  }
  return ''
}

// Spent workshop output cannot earn a fee on a later imported lot.
function reconcile(s,y){
  if(s.produced) for(const k of parts) if(s.produced[k]>y[k]) s.produced[k]=y[k]
}

// Workshop orders are atomic: a backed-up bin stops the machines before
// the refinery takes input from a competing hull or fitting order.
export function producePart(g,s,key){
  if(!parts.includes(key)) return 'Unknown component'
  if(!s.pop) return 'No crew'
  if(inventory(g,s)[key]>=bin) return key+' bins full · Load queued'
  const reason=craft(g,s,recipes[key])
  if(reason) return reason
  deposit(g,s,key)
  s.produced??={}
  s.produced[key]=Math.min(s.yard[key],(s.produced[key]||0)+1)
  return ''
}

function remaining(y){
  const bill={...project(y.job).bill}
  for(const k of fitting) bill[k]-=y.job.fitted[k]
  return bill
}

function missing(y){
  if(!y.job) return {}
  const bill=remaining(y), want=needs(y,bill), short={}
  for(const [i,k] of ore.entries()){
    const n=Math.ceil((want[products[i]]-y[products[i]])/2)-y[k]
    if(n>0) short[k]=n
  }
  for(const k of ['gas','jewel']) if(bill[k]>y[k]) short[k]=bill[k]-y[k]
  return short
}

export function shortage(g,s=home(g)){
  return Object.keys(missing(normalize(s.yard)))[0]||''
}

export function hullProgress(y){
  y=normalize(y)
  const {level,capacity,bill}=project(y.job)
  const total=fitting.reduce((n,k)=>n+bill[k],0)
  const fitted=fitting.reduce((n,k)=>n+y.job.fitted[k],0)
  return {level,capacity,bill:{...bill},fitted,total,progress:fitted/total}
}

function begin(g,s,kind,layout){
  if(!s.pop) return 'Found a port first.'
  if(!rate(g,s)) return 'Fit a slipway first'
  const y=inventory(g,s)
  if(y.job) return 'Slipway occupied.'
  const {name,level,layout:design}=plan(kind,layout)
  const starter=kind==='carrier' && derelict(g,s)
  y.job={kind,level,layout:copyLayout(design),owner:g.faction,last:g.turn,starter,fitted:starter?{...empty(),...installed}:empty()}
  // A welded frame carries the structural load of the next class.
  // Keep it whole while fitted so that cancellation can return it once.
  const blank=level-1
  if(!starter && blank>0 && s.frames?.[blank]){
    s.frames[blank]--
    y.job.blank=blank
    y.job.fitted.frame=plan(kind,design).bill.frame
  }
  return s.name+' · '+name+(starter?' · Tow one ferrite to repair the frame.':' ordered.')
}

export function startProject(g,level=nextLevel(g)){
  if(!Number.isSafeInteger(level) || level<1 || level>nextLevel(g) || home(g).yard?.job) return ''
  return begin(g,home(g),kindFor(level))
}

const describe=stock=>Object.entries(stock).filter(([,n])=>n).map(([k,n])=>n+' '+k).join(' · ')
const bins=(y,keys)=>keys.map(k=>y[k]+' '+k).join(' · ')

// A class above the pilot can press the same joint with less scrap.
// The input to each deeper weld is the previous class's finished frame.
function weldQuote(g,s,y){
  const level=g.helms?.at(-1)?.level||1
  const count=level===1?y.frame:s.frames?.[level-1]||0
  const press=g.ships?.some(h=>h.level===level+1 && h.layout && !factoryStatus(h.layout))
  const cost=press?4:7
  if(y.job || !s.pop || g.voyage || !g.ships?.length || count<cost) return
  return {level,cost,label:'Weld '+cost+' '+rank(level-1)+' frames → '+rank(level)+' frame'}
}

// Chart previews never create a yard or start a project.
export function yardView(g){
  const s=home(g), y=normalize(s.yard), orders=[]
  const lines=[bins(y,ore),bins(y,products),bins(y,parts)]
  const top=nextLevel(g)
  for(const [n,count] of Object.entries(s.frames||{})) if(count)
    lines.push(count+' '+rank(+n)+' frame · Fits '+rank(+n+1))
  if(top>=3 || y.gas || y.jewel) lines.push(bins(y,['gas','jewel']))
  if(!s.pop) return {stage:'No port',progress:0,lines:[...lines,'Found a port to commission ships.'],orders}
  if(!y.job){
    const options=['carrier','liner','warship']
    if(top>2) options.push(kindFor(top))
    for(const kind of options){
      const p=plan(kind)
      const starter=kind==='carrier' && derelict(g,s)
      const bill={...p.bill}
      if(s.frames?.[p.level-1]) delete bill.frame
      const label=(starter?'Restore ':'Build ')+p.name+' · '+(starter?'1 ferrite':describe(bill))
      orders.push({kind,label,level:p.level,capacity:p.capacity,name:p.name,starter,reason:p.level>top?'Build a carrier first':!rate(g,s)?'Fit a slipway first':''})
    }
    lines.push('Each ore makes two parts. Frame = 2 plates. Motor = plate + coil. Controller = coil + wafer.')
    return {stage:'Ready',progress:0,lines,orders,weld:weldQuote(g,s,y)}
  }
  const p=project(y.job), info=hullProgress(y), short=missing(y)
  const need=Object.keys(short)[0]||''
  const stage=need?'Needs '+need:info.progress===1?'Ready for launch':'Assembling'
  lines.unshift(info.fitted+' / '+info.total+' fitted · '+(need?'Bring '+describe(short):'All materials secured'))
  lines.push('To fit · '+(describe(remaining(y))||'Complete')+' · '+rate(g,s)+' per shift')
  if(y.crew) lines.push('Extra shifts · '+y.crew)
  orders.push({kind:'cancel',label:'Stop build · Keep parts'})
  return {stage:p.name+' · '+stage,...info,need,lines,orders}
}

export function yardOrder(g,kind,layout){
  if(kind==='weld'){
    const s=home(g), quote=yardView(g).weld
    if(!quote) return 'No frames ready'
    const {level,cost}=quote
    const y=inventory(g,s)
    s.frames??={}
    if(level===1){
      y.frame-=cost
      reconcile(s,y)
    }else s.frames[level-1]-=cost
    s.frames[level]=(s.frames[level]||0)+1
    return rank(level)+' frame ready for '+rank(level+1)
  }
  const option=yardView(g).orders.find(o=>o.kind===kind)
  if(!option || option.reason) return option?.reason||'Order unavailable'
  const s=home(g)
  if(kind!=='cancel'){
    if(layout!==undefined){
      if(option.starter) return 'Restore the derelict first'
      const reason=checkLayout(layout)
      if(reason) return reason
    }
    return begin(g,s,kind,layout)
  }
  const y=inventory(g,s)
  if(y.job.blank) s.frames[y.job.blank]++
  for(const k of fitting){
    if(k==='frame' && y.job.blank) continue
    const n=y.job.fitted[k]-(y.job.starter?installed[k]||0:0)
    if(n) unload(g,s,k,n)
  }
  y.job=null
  return s.name+' · Build stopped. Parts held in port.'
}

// Work backwards through the line so each piece moves one stage per shift.
// Only the materials still needed by this particular hull get processed.
function shift(y,limit){
  const bill=remaining(y)
  let worked=false, free=limit
  for(const k of fitting){
    const n=Math.min(free,bill[k],y[k])
    if(!n) continue
    y[k]-=n
    y.job.fitted[k]+=n
    bill[k]-=n
    free-=n
    worked=true
  }
  free=limit
  for(const k of parts){
    const recipe=Object.entries(recipes[k])
    const n=Math.min(free,bill[k]-y[k],...recipe.map(([input,c])=>Math.floor(y[input]/c)))
    if(n<=0) continue
    for(const [input,c] of recipe) y[input]-=c*n
    y[k]+=n
    free-=n
    worked=true
  }
  free=limit
  const want=needs(y,bill)
  for(const [i,k] of ore.entries()){
    const out=products[i]
    const n=Math.min(free,y[k],Math.ceil((want[out]-y[out])/2))
    if(n<=0) continue
    y[k]-=n
    y[out]+=n*2
    free-=n
    worked=true
  }
  return worked
}

export function commission(g,s,p,owner=g.faction){
  const ships=g.ships??=[]
  const serial=g.yardSerial=(g.yardSerial??ships.length)+1
  const layout=blueprint(p)
  const ship={id:'hull-'+serial,name:s.name+' '+p.name+' '+serial,
    level:p.level,capacity:performanceOf(layout).capacity,color:g.empires[owner].color,owner,
    layout,modules:layout.map(p=>p.kind)}
  if(p.rig){
    ship.rig=true
    ship.sortersInstalled=true
    s.rigId=ship.id
  }
  ships.push(ship)
  const text=ship.name+' launched. Ready to fly.'
  s.rumour=text
  g.log.unshift({star:s.id,turn:g.turn,text})
  if(g.log.length>64) g.log.pop()
  return text
}

export function finishYard(g,s=home(g),canLaunch=()=>true){
  if(!s.yard?.job || !s.pop) return ''
  const y=inventory(g,s), job=y.job
  if(hullProgress(y).progress<1 || !canLaunch(s,job.level)) return ''
  y.job=null
  const design=project(job)
  // The first repair unlocks the port itself. All its existing machinery
  // stays bolted in place, including edits made before the tow.
  return commission(g,s,job.starter?{...design,layout:stationPlan(s),rig:true}:design,job.owner)
}

// The first tow completes the derelict immediately. Later hauls add one
// working shift. Crew rescues add shifts only when there is productive work.
export function supplyYard(g,kind,amount=1,key='ferrite',canLaunch){
  if(!['ore','rescue','build'].includes(kind) || !Number.isSafeInteger(amount) || amount<1) return ''
  const s=home(g), y=inventory(g,s)
  if(kind==='rescue'){
    y.crew=Math.min(3,y.crew+amount)
    return 'Extra crew shifts · '+y.crew
  }
  let news=''
  if(kind==='ore'){
    const accepted=unload(g,s,key,amount)
    if(!accepted) return key+' bins full'
    news='+'+accepted+' '+key
  }
  if(!y.job || !s.pop) return news
  const count=kind==='ore' && key==='ferrite' && y.job.starter?3:1
  for(let i=0;i<count;i++) shift(y,rate(g,s))
  reconcile(s,y)
  return finishYard(g,s,canLaunch) || [news,yardView(g).stage].filter(Boolean).join(' · ')
}

export function advanceYards(g,canLaunch){
  let news=''
  for(const s of g.stars){
    if(!s.yard?.job || !s.pop || s.yard.job.last===g.turn) continue
    const y=inventory(g,s)
    y.job.last=g.turn
    const worked=shift(y,rate(g,s))
    if(y.crew && shift(y,rate(g,s))) y.crew--
    reconcile(s,y)
    const text=finishYard(g,s,canLaunch)
    if(s.id===g.location) news=text || (worked?yardView(g).stage:'')
  }
  return news
}
