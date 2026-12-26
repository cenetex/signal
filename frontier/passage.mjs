import { rank } from './classes.mjs'
// A sailing belongs to an edge and a clock slot. Opening the chart or
// cancelling a berth never rerolls the manifest or the reception.
import { available, withdraw, payable } from './materials.mjs'
import { rng } from './galaxy.mjs'
import { scale, passengers, WATCH } from './scales.mjs'

export { WATCH }
export const RADIUS=245
const PERIOD=18*60, BUBBLE=300
const names=['Dormouse','Albatross','Cathedral','Horizon','Peregrine','Citadel']
export function sailing(g,to,p) {
  const home=g.stars[g.location], next=g.stars[to]
  const lane=home.links.indexOf(to)
  if(lane<0 || !next) return {reason:'No direct line'}
  const clock=g.clock||0
  const offset=(7+lane*4+home.id%4)*60
  const depart=clock+PERIOD-((clock+PERIOD-offset)%PERIOD)
  const seed=(g.seed+home.id*1009+to*571+depart*17+g.level*2317)>>>0
  const random=rng(seed)
  const size=(home.id+lane+1)%3
  const capacity=48<<size
  const seats=Math.round(capacity*(0.42+random()*0.38))
  const loaded=Math.min(capacity,seats+Math.round((home.stock+next.stock)/2))
  const flag=home.owner||next.owner
  const reason=g.voyage?'Already booked':p.respawn?'Await recovery':p.tow?'Deliver or release the tow first':''
  return {name:names[size+3*(to%2)]+(g.level>1?' · '+rank(g.level):''),level:g.level,capacity,loaded,seed,depart,flag,
    color:g.empires[flag].color,reason,seconds:Math.ceil((depart-clock)/60)}
}

// The pilot can take a public berth, or take the helm of a commissioned
// hull. A private countdown starts when the tug reaches the clamps.
export function cargoLimit(g,ship,key='ferrite') {
  const slots=ship.level===2?8:Math.floor(ship.capacity/24)
  return Math.min(available(g.stars[g.location],key),slots+2*(ship.modules?.filter(k=>k==='cargo').length||0))
}

export function charter(g,to,p,level,command,chart=scale(g,level)) {
  const ticket=sailing(chart,to,p)
  if(ticket.reason || !command) return ticket
  const ship=g.ships?.find(s=>s.id===command.id && s.level===level)
  if(!ship) return {reason:'No ship of this class'}
  const mineral=command.mineral||'ferrite'
  const freight=command.freight?cargoLimit(g,ship,mineral):0
  const loaded=Math.max(1,Math.round(ship.capacity*ticket.loaded/ticket.capacity))
  return {...ticket,name:ship.name,owned:ship.id,flag:ship.owner,color:ship.color,
    capacity:ship.capacity,loaded,freight,mineral,layout:ship.layout,modules:ship.modules,depart:null,seconds:3}
}

export function reserve(g,to,p,level=1,command=null) {
  if(to===null && g.voyage?.phase==='waiting') {
    g.voyage=null
    return true
  }
  const chart=scale(g,level)
  const ticket=charter(g,to,p,level,command,chart)
  if(ticket.reason) return false
  const target=chart.stars[to]
  g.voyage={...ticket,from:chart.location,port:{name:target.name,patrol:target.patrol,danger:target.danger,address:target.address},to,x:0,y:0,r:75,progress:0,phase:'waiting',
    raiders:[],patrol:g.stars[g.location].patrol,side:1,repelled:0,lost:0,shot:null}
  return true
}

export function dockable(p) {
  return !p.tow && !p.respawn && Math.hypot(p.x,p.y)<=RADIUS
}

function drop(g,v) {
  const port=v.level>1?v.port:g.stars[v.to]
  v.patrol=port.patrol
  v.phase='arrival'
  v.elapsed=0
  v.progress=0
  const roll=rng(v.seed^0xa7cd0341)
  // Patrols reduce the published risk. Use exactly that risk on emergence.
  if(roll()*100>=port.danger) return
  const count=2+Math.floor(port.danger/30)
  for(let i=0;i<count;i++){
    const side=i%2 ? -1:1
    const y=(roll()<0.5?-1:1)*(300+roll()*140)
    const x=side*(940+roll()*60)
    v.raiders.push({x,y,side,ox:x,oy:y,hit:0,hp:48,deadline:260+i*61})
  }
}

// A and D select a broadside. Holding the cutter intercepts the nearest
// boarder on that side. Each flight has its own visible closing time.
function intercept(v,input) {
  if(input.turn) v.side=Math.sign(input.turn)
  if(v.shot && --v.shot.life<=0) v.shot=null
  const target=v.raiders.find(r=>r.side===v.side)
  if(input.action && target) {
    target.hit=1
    target.hp-=(v.owned && v.level===2?2:1)*(v.modules?.includes('battery')?2:1)
    if(!v.shot || v.shot.life<3) v.shot={x:target.x,y:target.y,life:6,side:v.side}
  }
  for(const r of v.raiders){
    const f=Math.min(1,v.elapsed/r.deadline)
    r.x=r.ox*(1-f)+r.side*400*f
    r.y=r.oy*(1-f)+Math.sign(r.oy)*115*f
    r.hit=Math.max(0,r.hit-0.09)
    if(r.hp<=0) v.repelled++
    else if(f===1) {
      const lost=Math.min(v.loaded-1,Math.max(2,Math.ceil(v.capacity/25)))
      v.loaded-=lost
      v.lost+=lost
      if(v.freight && lost) v.freight--
    }
  }
  v.raiders=v.raiders.filter(r=>r.hp>0 && v.elapsed<r.deadline)
}

// Called once per 60 Hz step. The host swaps belts only on the drop event.
// A player can miss a ship, but is never stranded for lack of money.
export function passage(g,p,input) {
  g.clock=(g.clock||0)+1
  const v=g.voyage
  if(!v) return
  if(v.phase==='waiting'){
    if(input.action && dockable(p)) {
      v.phase='aboard'
      v.boarded=g.clock
      if(v.owned){
        v.depart=g.clock+v.seconds*60
        const port=g.stars[g.location]
        v.mineral??='ferrite'
        v.freight=Math.min(v.freight||0,available(port,v.mineral))
        v.payable=payable(port,v.mineral,v.freight)
        if(v.freight) withdraw(port,v.mineral,v.freight)
      }
    } else if(!v.owned && g.clock>=v.depart){
      Object.assign(v,sailing(scale(g,v.level),v.to,p),{reason:''})
      return 'missed'
    } else return
  }
  if(v.phase==='aboard'){
    v.progress=(g.clock-v.boarded)/Math.max(1,v.depart-v.boarded)
    if(g.clock<v.depart) return
    v.phase='warp'
    v.bubble=BUBBLE+Math.min(4,v.level-1)*45
    v.progress=0
    return 'depart'
  }
  if(v.phase==='warp'){
    v.progress=(g.clock-v.depart)/v.bubble
    if(g.clock<v.depart+v.bubble) return
    drop(g,v)
    return 'drop'
  }
  v.elapsed++
  v.progress=Math.min(1,v.elapsed/180)
  if(v.raiders.length) {
    intercept(v,input)
    if(!v.raiders.length) v.clearAt=v.elapsed+75
  }
  if(v.elapsed>=(v.clearAt||195) && !v.raiders.length) return 'release'
}

export function forecast(g,p,touch) {
  const v=g.voyage, dest=v.level>1?v.port:g.stars[v.to], seconds=Math.max(0,Math.ceil((v.depart-g.clock)/60))
  const out=(title,hint,verb,goal=null)=>({title,hint,verb,goal,radio:{
    name:v.name.toUpperCase(),frequency:v.loaded+' / '+v.capacity+' '+passengers(v.level).toUpperCase(),
    quote:dest.name+' · '+(v.phase!=='arrival'?(v.brief||'Unsurveyed'):
      (dest.patrol?dest.patrol+(dest.patrol===1?' patrol ship':' patrol ships'):'No patrol')+' · '+dest.danger+'% ambush risk')
  }})
  const key=touch?'Board':'Space'
  if(v.owned && v.phase==='waiting') return out('Command '+v.name+' · '+dest.name,
    dockable(p)?'Press '+key+' to launch'+(v.freight?' with up to '+v.freight+' '+v.mineral+'.':'.'):
      'Fly within 245 m of the port to take command.','Board',v)
  if(v.phase==='waiting') return out('Board for '+dest.name+' · '+seconds+'s',
    dockable(p)?'Press '+key+' to dock. Departure is on schedule.':'Fly within 245 m of the port. Missed ships roll over.', 'Board',v)
  if(v.phase==='aboard') return out('Cast off in '+seconds+'s',v.owned?v.name+' · '+v.freight+' '+(v.mineral||'ferrite')+' aboard. Cover the drop.':'Manifest secured. Take the guns on arrival.','Docked')
  if(v.phase==='warp') return out('Alcubierre transit · '+dest.name,'On emergence, '+(touch?'tap left or right, hold Fire.':'select a side with A or D. Hold Space to fire.'),'Stand by')
  if(v.raiders.length) {
    const left=v.raiders.filter(r=>r.side===-1).length
    return out('Ambush · '+left+' left · '+(v.raiders.length-left)+' right',
      (v.side<0?'Left':'Right')+' battery ready. '+(touch?'Tap arrows to aim. Hold Fire.':'A or D to aim. Hold Space to fire.'),'Fire')
  }
  return out(dest.name+' · '+(v.lost?v.lost+' ships taken':'All clear'),
    v.repelled?v.repelled+' attackers turned back. Releasing clamps.':'Securing the arrival lane. Helm control resumes shortly.','Docked')
}

// A raiding party circles in from the edge of the belt for one watch.
// Its position, graphic and cutter range all come from the same clock.
export function raider(g) {
  const s=g.stars[g.location]
  if(s.patrol || s.truce || s.owner===4) return
  const fleet=g.fleets.find(f=>f.kind==='raid' && f.to===s.id)
  if(!fleet) return
  const angle=fleet.from+(g.clock%WATCH)*0.0009
  const range=410-300*(g.clock%WATCH)/WATCH
  return {fleet,x:range*Math.cos(angle),y:range*Math.sin(angle),angle:angle+1.83,
    id:'boarding',r:16,kind:'raider',seconds:Math.ceil((WATCH-g.clock%WATCH)/60)}
}

export function repel(r,p,input,reach) {
  if(!r || p.handling?.laser===false || p.tow || p.respawn || p.beam) return false
  if(!input.action || Math.hypot(p.x-r.x,p.y-r.y)>reach){
    r.fleet.cut=0
    return false
  }
  // The same tool that cuts ferrite severs the leading ship's tow gear.
  input.action=false
  r.fleet.cut=(r.fleet.cut||0)+1
  return r.fleet.cut>=75
}
