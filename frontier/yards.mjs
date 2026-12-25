// One ore lot becomes two plates, one drive section, then one fitted section.
// Inventory stays with the port. A commissioned vessel follows its pilot.
const plans = {
  carrier: {name:'Carrier',level:1,capacity:48,lots:2,cost:2},
  liner:   {name:'Liner',level:1,capacity:96,lots:4,cost:4},
  warship: {name:'Warship',level:2,capacity:48,lots:8,cost:6}
}
const bin = 24
const home = g=>g.stars[g.location]
const initial = (g,s)=>({ore:!g.address && s.id===0?1:0,plates:0,sections:0,crew:0,job:null})
const yard = (g,s)=>s.yard??=initial(g,s)
const price = s=>s.ore>=2?1:2
const rate = (g,s)=>1+s.development+Number(g.empires[s.owner].tech>=2)+Number(!!s.citadel)
const remaining = (y,p)=>Math.max(0,p.lots-y.job.fitted-y.sections-y.plates/2)
const inventory = y=>y.ore+' ore · '+y.plates+' plates · '+y.sections+(y.sections===1?' section':' sections')
const fee = s=>price(s)===1?'1 supply':'2 supplies'

// Painting the slipway never needs the order list or localized strings.
export function hullProgress(y){
  const {kind,fitted}=y.job
  const p=plans[kind]
  // A cancelled order can leave more components than this hull needs.
  const refined=Math.min(p.lots-fitted,y.sections+y.plates/2)
  const fabricated=Math.min(p.lots-fitted,y.sections)
  const progress=(3*fitted+fabricated+refined)/(3*p.lots)
  return {progress,refined,fabricated,level:p.level,capacity:p.capacity}
}

// Chart previews must not create a yard or claim Prospect's starting ore.
export function yardView(g){
  const s=home(g), y=s.yard??initial(g,s)
  const orders=[], lines=[inventory(y)+' · '+s.stock+(s.stock===1?' supply':' supplies')]
  if(!s.pop) return {stage:'No port',progress:0,lines:[...lines,'Found a port to commission ships.'],orders}
  if(!y.job){
    for(const [kind,p] of Object.entries(plans)){
      const label='Build '+p.name+' · '+p.capacity+(p.level===1?' tugs':' carriers')
      const reason=p.level===2 && !g.ships?.some(ship=>ship.level===1)?'Build a carrier first':
        s.stock<p.cost?'Need '+p.cost+' supplies':''
      orders.push({kind,label:label+' · '+p.cost+' supplies',reason})
    }
    lines.push('Carrier 2 ore · Liner 4 · Warship 8')
    lines.push('Miners use '+fee(s)+' per missing lot. Haul ore to save supplies.')
    if(y.crew) lines.push(y.crew+(y.crew===1?' extra crew shift ready':' extra crew shifts ready'))
    return {stage:'Ready',progress:0,lines,orders}
  }
  const {kind,fitted}=y.job
  const p=plans[kind], missing=remaining(y,p)
  const need=Math.max(0,missing-y.ore)
  const {progress,refined,fabricated}=hullProgress(y)
  const blocked=need && !y.ore && !refined && s.stock<price(s)
  const stage=blocked?'Awaiting ore':missing?'Refining':refined>fabricated?'Fabricating':'Assembling'
  lines.push(fitted+' / '+p.lots+' fitted · '+rate(g,s)+' per shift'+(y.crew?' · '+y.crew+(y.crew===1?' extra shift':' extra shifts'):''))
  if(need) lines.push('Need '+need+' ore. Miners draw '+fee(s)+' per lot automatically.')
  else lines.push('All ore secured. Crews work each watch.')
  orders.push({kind:'cancel',label:'Stop build · Keep parts, lose deposit'})
  return {stage:p.name+' · '+stage,level:p.level,capacity:p.capacity,progress,lines,orders}
}

export function yardOrder(g,kind){
  const option=yardView(g).orders.find(o=>o.kind===kind)
  if(!option || option.reason) return option?.reason||'Order unavailable'
  const s=home(g), y=yard(g,s)
  if(kind==='cancel'){
    y.sections+=y.job.fitted
    y.job=null
    return s.name+' · Build stopped. Parts held in port.'
  }
  const p=plans[kind]
  s.stock-=p.cost
  y.job={kind,fitted:0,owner:g.faction,last:g.turn}
  return s.name+' · '+p.name+' ordered. '+p.cost+' supplies spent.'
}

export function receiveFreight(g,units){
  if(!Number.isSafeInteger(units) || units<1) return 0
  const y=yard(g,home(g))
  const accepted=Math.min(units,bin-y.ore)
  y.ore+=accepted
  return accepted
}

function refine(y,p,limit){
  const lots=Math.min(y.ore,remaining(y,p),limit)
  y.ore-=lots
  y.plates+=2*lots
  return lots
}

// Run the line in reverse order. This prevents an ore lot from passing
// through multiple stations in a single shift, even at a developed port.
function shift(y,p,limit){
  const fit=Math.min(limit,p.lots-y.job.fitted,y.sections)
  y.sections-=fit
  y.job.fitted+=fit
  const made=Math.min(limit,p.lots-y.job.fitted-y.sections,y.plates/2)
  if(made>0){
    y.plates-=2*made
    y.sections+=made
  }
  return refine(y,p,limit)>0 || made>0 || fit>0
}

function launch(g,s,y,p){
  const owner=y.job.owner
  y.job=null
  return commission(g,s,p,owner)
}

// The automated line and flight contracts issue the same registered hulls.
export function commission(g,s,p,owner=g.faction){
  const ships=g.ships??=[]
  const serial=g.yardSerial=(g.yardSerial??ships.length)+1
  const ship={id:'hull-'+serial,name:s.name+' '+p.name+' '+serial,
    level:p.level,capacity:p.capacity,color:g.empires[owner].color,owner}
  ships.push(ship)
  const text=ship.name+' launched. Ready to fly.'
  s.rumour=text
  g.log.unshift({star:s.id,turn:g.turn,text})
  if(g.log.length>64) g.log.pop()
  return text
}

// A flown load goes straight into the furnace. Rescued crews take a
// second shift. Relay and dock construction permanently improve local
// throughput via the port's development, plus one immediate work shift.
export function supplyYard(g,kind,amount=1){
  if(!['ore','rescue','build'].includes(kind) || !Number.isSafeInteger(amount) || amount<1) return ''
  const s=home(g), y=yard(g,s)
  const p=y.job && plans[y.job.kind]
  if(kind==='ore'){
    const accepted=receiveFreight(g,amount)
    if(!accepted) return 'Ore bins full'
    if(p && refine(y,p,accepted)) return 'Ore refined · '+inventory(y)
    return '+'+accepted+' yard ore'
  }
  if(kind==='rescue'){
    y.crew=Math.min(3,y.crew+amount)
    return 'Extra crew shifts · '+y.crew
  }
  if(p && shift(y,p,rate(g,s))){
    if(y.job.fitted===p.lots) return launch(g,s,y,p)
    return s.name+' yard · '+inventory(y)
  }
  return s.name+' yard · '+rate(g,s)+' per shift'
}

export function advanceYards(g){
  let news=''
  for(const s of g.stars){
    const y=s.yard
    if(!y?.job || !s.pop || y.job.last===g.turn) continue
    y.job.last=g.turn
    const p=plans[y.job.kind], limit=rate(g,s)
    // One paid consignment per watch, only when the job still needs ore.
    if(y.ore<remaining(y,p) && s.stock>=price(s)){
      s.stock-=price(s)
      y.ore++
    }
    const worked=shift(y,p,limit)
    if(y.crew && shift(y,p,limit)) y.crew--
    if(y.job.fitted===p.lots){
      const text=launch(g,s,y,p)
      if(s.id===g.location) news=text
    } else if(s.id===g.location){
      news=worked?yardView(g).stage+' · '+inventory(y):s.name+' yard needs ore.'
    }
  }
  return news
}
