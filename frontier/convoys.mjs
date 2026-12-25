// A local captain runs one line. Keep the manifest on the route while the
// pilot changes decks. Only a sector watch settles the shipment.
import { rng } from './galaxy.mjs'
import { WATCH } from './passage.mjs'
import { deed } from './society.mjs'
import { deposit, shortage, unload } from './yards.mjs'
import { available, depot, goods, withdraw, payable } from './materials.mjs'
import { deposits } from './geology.mjs'

const touches=(r,id)=>r.from===id || r.to===id
const sailing=r=>r.active || r.cargo>0
const guarded=s=>s.guards>0 || s.escort>0 || s.truce>0

export function lanes(g){
  const home=g.stars[g.location], routes=g.routes||[]
  const licensed=g.ships?.some(s=>s.level===1)
  const busy=routes.some(r=>r.from===home.id && sailing(r))
  return home.links.map(to=>{
    const dest=g.stars[to]
    const route=routes.find(r=>touches(r,home.id) && touches(r,to))||null
    // A report bought from another pilot reveals the port, but it never
    // sets visited. A personal survey remains valid after prices go stale.
    const reason=route?.active?'':route?.cargo?'Final shipment in flight':
      !licensed?'Build a carrier first':
      !dest.visited?'Fly to '+dest.name+' to survey it':
      !home.pop?'Settle this port first':!dest.pop?'Settle '+dest.name+' first':
      busy?home.captain+' already runs a line':
      !home.ships?'Need a local crew':''
    return {to,name:dest.name,reason,route}
  })
}

export function assign(g,to,order='auto'){
  if(g.voyage) return 'Finish the crossing first.'
  const lane=lanes(g).find(row=>row.to===to)
  if(!lane) return 'No direct lane.'
  if(lane.reason) return lane.reason
  if(order!=='auto' && !goods.includes(order)) return 'Unknown cargo.'
  const r=lane.route
  if(r?.active){
    r.active=false
    r.status=r.cargo?'Final shipment · '+r.status:'Off duty'
    return r.captain+(r.cargo?' will stop after this shipment.':' off duty.')
  }
  const from=g.location, captain=g.stars[from].captain
  const route=r||{id:(g.address||'home')+':'+from+':'+to,delivered:0,lost:0,proceeds:0}
  if(!r) (g.routes??=[]).push(route)
  Object.assign(route,{from,to,captain,order,active:true})
  depart(g,route)
  return captain+' to '+lane.name+' · '+route.status
}

function threat(g,r){
  const a=g.stars[r.from], b=g.stars[r.to]
  for(const s of [b,a]){
    if(guarded(s)) continue
    const raid=g.fleets.find(f=>f.kind==='raid' && f.to===s.id)
    if(raid) return {base:raid.from,target:s.id,scheduled:true}
  }
  // A passing ship may also be boarded between ports. Use real nearby
  // hunters; an unguarded lane alone cannot conjure pirates.
  for(const s of [b,a]){
    if(guarded(s)) continue
    const den=[s,...s.links.map(i=>g.stars[i])].find(t=>t.owner===4 && t.ships)
    if(!den) continue
    const seed=g.seed+g.turn*131071+r.from*1831+r.to*313+s.id
    if(rng(seed)()*100<s.danger) return {base:den.id,target:s.id,scheduled:false}
  }
  return null
}

function depart(g,r){
  const a=g.stars[r.from], b=g.stars[r.to]
  r.watch=g.turn
  r.threat=false
  r.attack=null
  if(!a.pop || !b.pop || !a.ships){
    r.status='Awaiting crew'
    return
  }
  depot(a)
  const need=shortage(g,b)
  const incoming=key=>g.routes.reduce((n,line)=>n+(line.to===b.id && line.mineral===key?line.cargo||0:0),0)
  const room=key=>(b.yard?.[key]||0)+incoming(key)<24
  const options=!r.order || r.order==='auto'?[need,...deposits(a),...goods]:[r.order]
  const key=options.find(k=>k && available(a,k) && room(k))
  if(!key){
    r.status=options.some(k=>available(a,k))?'Destination full':'Awaiting '+(r.order==='auto'?'cargo':r.order||'cargo')
    return
  }
  r.fee=payable(a,key,1)*2
  withdraw(a,key,1)
  r.mineral=key
  r.cargo=1
  r.trip=r.id+':'+g.turn
  r.start=(g.clock||0)%WATCH
  r.attack=threat(g,r)
  r.threat=!!r.attack
  r.protected=false
  r.failed=false
  const risk=r.attack?.scheduled?'Raid from '+g.stars[r.attack.base].name:
    r.threat?'Blackwake ambush':guarded(a)&&guarded(b)?'Patrolled':'Clear'
  r.status=risk+' · 1 '+key+' due next watch'
}

function settle(g,r){
  const a=g.stars[r.from], b=g.stars[r.to], cargo=r.cargo
  r.cargo=0
  const key=r.mineral||'ferrite'
  const atk=r.attack
  const raided=atk && g.stars[atk.base].owner===4 && !guarded(g.stars[atk.target])
  if(r.failed || (r.threat && raided)){
    const base=g.stars[atk.base]
    r.lost++
    if(base.owner===4) unload(g,base,key,cargo)
    b.scrap=Math.min(24,b.scrap+cargo)
    return r.captain+' · Blackwake took '+cargo+' '+key+' bound for '+b.name
  }
  const accepted=deposit(g,b,key,cargo)
  if(!accepted){
    unload(g,a,key,cargo)
    return r.captain+' · '+b.name+' full. Cargo returned.'
  }
  r.delivered++
  r.proceeds=Math.min(12,r.proceeds+(r.fee??2)*accepted)
  return r.captain+' · '+b.name+' received '+accepted+' '+key
}

export function stepRoutes(g){
  let news=''
  const due=g.routes?.filter(r=>sailing(r) && r.watch!==g.turn)
  if(!due?.length) return ''
  for(const r of due){
    if(r.cargo){
      const result=settle(g,r)
      if(touches(r,g.location)) news=result
    }
    r.status='Off duty'
  }
  for(const r of due){
    if(!r.active) continue
    depart(g,r)
    if(r.threat && touches(r,g.location)) news=r.captain+' · '+r.status
  }
  return news
}

export function convoy(g){
  let chosen
  for(const r of g.routes||[]){
    if(!r.cargo || r.failed || !touches(r,g.location)) continue
    if(r.threat){chosen=r;break}
    if(!chosen || chosen.protected) chosen=r
  }
  if(!chosen) return null
  const {trip:id,captain,from,to,cargo,threat,start}=chosen
  const progress=Math.max(0,((g.clock||0)%WATCH-start)/(WATCH-start))
  return {id,captain,mineral:chosen.mineral||'ferrite',from:g.stars[from].name,to:g.stars[to].name,cargo,
    threat,protected:chosen.protected,progress,seconds:Math.ceil((WATCH-(g.clock||0)%WATCH)/60)}
}

function manifest(g,id){
  return g.routes?.find(r=>r.trip===id && r.cargo && !r.failed && !r.protected && touches(r,g.location))
}

export function protect(g,id){
  const r=manifest(g,id)
  if(!r) return ''
  r.protected=true
  r.threat=false
  r.status='Escorted · 1 '+(r.mineral||'ferrite')+' due next watch'
  const atk=r.attack
  if(atk?.scheduled){
    const i=g.fleets.findIndex(f=>f.kind==='raid' && f.from===atk.base && f.to===atk.target)
    if(i>=0){
      g.fleets.splice(i,1)
      deed(g,'screen',atk.target)
      for(const other of g.routes){
        if(other.threat && other.attack.target===atk.target){
          other.threat=false
          other.status='Patrolled · 1 '+(other.mineral||'ferrite')+' due next watch'
        }
      }
    }
  }
  return r.captain+' safe · '+r.cargo+' '+(r.mineral||'ferrite')+' to '+g.stars[r.to].name
}

export function miss(g,id){
  const r=manifest(g,id)
  if(!r?.threat) return ''
  r.failed=true
  r.threat=false
  r.status='Boarded · loss due next watch'
  return r.captain+' boarded · '+r.cargo+' '+(r.mineral||'ferrite')+' at risk'
}
