// Each depth has its own local flight frame. Distant hulls in the sky have
// no mass here. The host owns transfer through the next ship's bay.
import { rng, placeName } from './galaxy.mjs'
import { performanceOf } from './parts.mjs'

const dt=1/60, tau=2*Math.PI
const clamp=(x,min,max)=>Math.min(max,Math.max(min,x))
const distance=(a,b)=>Math.hypot(a.x-b.x,a.y-b.y)
const reach=550
const missions=['recovery','freight','patrol']
export function missionKind(level){return missions[level%3]}
export function bay(f){ return {x:f?.berthX??575,y:0} }

function laneDistance(p,a,b){
  const x=b.x-a.x,y=b.y-a.y
  const t=clamp(((p.x-a.x)*x+(p.y-a.y)*y)/(x*x+y*y),0,1)
  return Math.hypot(p.x-a.x-t*x,p.y-a.y-t*y)
}

export function makeField(seed,ship){
  const level=ship.level
  const key=(seed^Math.imul(level,0x73b4569d))>>>0
  const random=rng(key)
  const ports=[],rocks=[],traffic=[]
  function port(kind,x,y){
    const main=kind==='station',mine=kind==='mine'
    const name=placeName(key,ports.length)+(main?' Exchange':mine?' Mine':' Forge')
    ports.push({kind,name,x,y,r:main?205:mine?155:170,
      color:main?'#89ffe4':mine?'#ffbc60':'#95bbff',ready:0})
  }
  // The first arm has a clear run past the hangar, with a second route
  // across the bow. Outer berths pay a premium for the longer haul.
  // Keep the exchange within boarding reach on arrival. New sectors tip
  // the mining lane left or right, opening a shelf for the cargo corridor.
  const terrain=rng(key^0x6d2b79f5)
  const depth=Math.log2(level)
  const reachScale=1+Math.min(.85,depth*.12)
  const berthX=level===1?575:Math.round(590+terrain()*160+Math.min(135,depth*24))
  const offset=(terrain()-.5)*.84
  port('station',-Math.round(396*Math.cos(offset)),Math.round(396*Math.sin(offset)))
  port('mine',Math.round((1320+random()*155)*reachScale),0)
  const side=random()<.5?-1:1
  port('mine',-Math.round(terrain()*320),side*(640+Math.round(random()*85)))
  port('refinery',-Math.round(875+terrain()*220),side*Math.round(435+terrain()*440))
  const radius=Math.round(3210+depth*590)
  const start=random()*tau, count=5+Math.min(7,Math.floor(depth+terrain()*3))
  for(let i=0;i<count;i++){
    const a=start+tau*(i+random()*.33)/count
    const d=radius*(.69+random()*.22)
    port(i%2?'refinery':'mine',Math.round(Math.cos(a)*d),Math.round(Math.sin(a)*d))
  }
  const hub=ports[0]
  const mines=ports.filter(p=>p.kind==='mine')
  const anchor={x:berthX,y:0}
  const reef=terrain(), span=47+Math.min(42,Math.floor(depth*9))
  for(let i=0;i<350 && rocks.length<span;i++){
    // A ring, two tidal streams or a loose belt. Preserve passage down
    // every working lane and around both ends of the docking approach.
    const t=random()
    const a=reef<.33?start+Math.PI*(i%2)+t*2.6+random()*.42:random()*tau
    const d=radius*(reef>.68 && i%4 ? .49+random()*.18 : .15+t*.85)
    const rock={id:'reef'+i,x:Math.round(d*Math.cos(a)),y:Math.round(d*Math.sin(a)),r:30+Math.floor(random()*66)}
    if(distance(rock,shipOrigin)<rock.r+290 || distance(rock,anchor)<rock.r+490) continue
    if(ports.some(p=>distance(p,rock)<p.r+rock.r+140)) continue
    if(rocks.some(b=>distance(b,rock)<b.r+rock.r+105)) continue
    if(mines.some(m=>laneDistance(rock,m,hub)<rock.r+110)) continue
    if(laneDistance(rock,shipOrigin,ports[1])<rock.r+110 ||
       laneDistance(rock,shipOrigin,ports[2])<rock.r+110) continue
    rocks.push(rock)
  }
  for(let i=1;i<ports.length;i++){
    const kind=ports[i].kind==='mine'?'hauler':'escort'
    const npc={kind,from:i,phase:i===2 ? .28 : random()*2,r:kind==='hauler'?26:18,
      color:kind==='hauler'?'#ffd593':'#8df6fc',name:placeName(key,10+i),hit:0}
    traffic.push(npc)
    position(npc,ports)
  }
  const field={seed,level,ports,traffic,rocks,radius,berthX,layout:2,tick:0,shot:null,cargo:0,refined:false,
    runs:0,raid:0,nextRaid:0,ship:{...ship,x:0,y:0,angle:0,vx:0,vy:0,r:65,turn:0,
      thrust:false,boost:false,braking:false,reverse:false,stopping:false,backHeld:false}}
  if(ship.rig){
    // The claim sits off the launch lane. A crossing rock passes the
    // mooring after 24 seconds, leaving the route to the bay clear.
    rocks.push({id:'claim',x:0,y:-190,r:62},
      {id:'drifter',drifter:true,r:45,...crossing})
    field.warning=''
    moor(field,ship.anchored!==false)
  }
  prepareMission(field)
  if(field.mission==='patrol') launchRaid(field)
  return field
}
const shipOrigin={x:0,y:0}
const crossing={x:-1728,y:1008,vx:72,vy:-42}

// Keep the tug's brake latch: only a new press from zero engages reverse.
// Heavier ships respond more slowly and retain their transverse velocity.
function helm(p,input){
  const {thrust,turn:steer}=performanceOf(p.layout)
  const scale=100*(1+.18*Math.log2(p.level))
  const inertia=scale/thrust, yaw=scale/steer
  const turn=input.park?0:clamp(input.turn||0,-1,1)
  p.turn+=(turn-p.turn)*.18/yaw
  if(Math.abs(p.turn)<.001) p.turn=0
  p.angle+=p.turn*2*dt/yaw
  if(p.angle>Math.PI) p.angle-=tau
  if(p.angle< -Math.PI) p.angle+=tau
  const throttle=input.park?0:clamp(input.thrust||0,0,1)
  const back=!input.park && !!input.brake
  const speed=Math.hypot(p.vx,p.vy)
  p.thrust=throttle>0
  p.boost=p.thrust && !!input.boost
  p.stopping=!p.thrust && speed>0 && (p.stopping || (p.reverse && !back))
  p.reverse=back && !p.thrust && (p.backHeld?p.reverse:speed===0)
  p.backHeld=back
  p.braking=p.stopping || !!input.park || (back && !p.thrust && !p.reverse)
  if(p.braking){
    const impulse=(p.stopping?680:330)*dt/inertia
    const f=speed>impulse?1-impulse/speed:0
    p.vx=f?p.vx*f:0
    p.vy=f?p.vy*f:0
    if(!f){p.stopping=false;p.braking=!!input.park||back}
  } else if(p.thrust || p.reverse){
    const a=(p.reverse?-235:throttle*(p.boost?575:315))*dt/inertia
    p.vx+=a*Math.cos(p.angle)
    p.vy+=a*Math.sin(p.angle)
  } else if(speed<.5) p.vx=p.vy=0
  const max=Math.max(speed,p.boost?535:p.reverse?205:355)
  const drag=Math.min(1/(1+.29*dt),max/Math.max(1,Math.hypot(p.vx,p.vy)))
  p.vx*=drag
  p.vy*=drag
}

function moor(field,attach){
  const p=field.ship
  let nearest=null,limit=80
  if(attach){
    for(const rock of field.rocks){
      if(rock.drifter) continue
      const gap=distance(rock,p)-rock.r-p.r
      if(gap>limit) continue
      limit=gap
      nearest=rock
    }
  }
  field.anchorRock=nearest
  p.anchored=!!nearest
}

// First contact of the two circles at their current relative velocity.
function warning(p,rock,dx,dy,gap){
  const vx=p.vx-rock.vx,vy=p.vy-rock.vy
  const closing=-(vx*dx+vy*dy), speed2=vx*vx+vy*vy
  const disc=closing*closing-speed2*(dx*dx+dy*dy-gap*gap)
  if(closing<=0 || disc<0) return ''
  const seconds=(closing-Math.sqrt(disc))/speed2
  return seconds>0 && seconds<=12?'Impact in '+Math.ceil(seconds)+'s':''
}

function drift(field,input){
  const p=field.ship
  const brake=input.brake && !input.park && !input.thrust
  const anchor=(p.anchored || brake) && (p.layout?.some(m=>m.kind==='anchor') ?? p.modules?.includes('anchor') ?? p.rig)
  if(p.anchored && (!anchor || (!input.park && input.thrust>0))) moor(field,false)
  if(anchor && brake && !p.anchored && !p.vx && !p.vy) moor(field,true)
  if(p.anchored){
    p.vx=p.vy=0
    helm(p,{turn:input.turn,park:input.park})
  }else{
    helm(p,input)
    if(anchor && brake && !p.vx && !p.vy) moor(field,true)
  }
  const d=Math.hypot(p.x,p.y)
  if(!p.anchored && d>field.radius){
    const pull=Math.min(990,2.5*(d-field.radius))*dt/d
    p.vx-=pull*p.x
    p.vy-=pull*p.y
  }
  p.x+=p.vx*dt
  p.y+=p.vy*dt
  for(const rock of field.rocks){
    if(rock.drifter){
      rock.x+=rock.vx*dt
      rock.y+=rock.vy*dt
      if(Math.hypot(rock.x,rock.y)>field.radius+300) Object.assign(rock,crossing)
    }
    const dx=p.x-rock.x,dy=p.y-rock.y,gap=p.r+rock.r
    if(rock.drifter) field.warning=warning(p,rock,dx,dy,gap)
    if(dx*dx+dy*dy>=gap*gap) continue
    const length=Math.hypot(dx,dy)
    const nx=length?dx/length:1, ny=length?dy/length:0
    p.x=rock.x+nx*gap
    p.y=rock.y+ny*gap
    if(p.anchored) moor(field,false)
    const normal=Math.min(0,(p.vx-(rock.vx||0))*nx+(p.vy-(rock.vy||0))*ny)
    // The drifting rock has half the hull's mass. Both recoil, so the
    // rock cannot keep pushing a stationary pilot across the sector.
    const impulse=(rock.drifter ? .6 : 1.24)*normal
    p.vx-=impulse*nx
    p.vy-=impulse*ny
    if(rock.drifter){
      rock.vx+=2*impulse*nx
      rock.vy+=2*impulse*ny
    }
    rock.hit=12
  }
}

// Traffic runs between real ports. Use phase rather than wall time so
// archived convoys resume at exactly the same place after a descent.
function position(npc,ports){
  const a=ports[npc.from], b=ports[0], inbound=npc.phase<1
  const f=inbound?npc.phase:2-npc.phase
  npc.x=a.x+f*(b.x-a.x)
  npc.y=a.y+f*(b.y-a.y)
  npc.angle=Math.atan2(b.y-a.y,b.x-a.x)+(inbound?0:Math.PI)
}

function launchRaid(field){
  const haulers=field.traffic.filter(n=>n.kind==='hauler')
  const prey=haulers[(field.raid+1)%haulers.length]
  // The opening interception comes towards the launch point. Further
  // threats cross the lane from abeam, allowing time to change course.
  const a=field.raid ? prey.angle+(field.raid%2?1:-1)*Math.PI/2 : Math.atan2(prey.y,prey.x)
  const span=field.raid?1540:470
  const x=prey.x+span*Math.cos(a),y=prey.y+span*Math.sin(a)
  field.traffic.push({kind:'raider',name:'Blackwake',x,y,r:22,color:'#ff526c',
    angle:a+Math.PI,target:prey.from,hp:36,hit:0})
  field.raid++
}

function patrol(f,raider,input){
  const prey=f.traffic.find(n=>n.from===raider.target)
  const d=distance(raider,prey)
  raider.angle=Math.atan2(prey.y-raider.y,prey.x-raider.x)
  const step=Math.min(d,134*dt)
  raider.x+=step*Math.cos(raider.angle)
  raider.y+=step*Math.sin(raider.angle)
  if(input.action && distance(f.ship,raider)<=reach){
    f.shot={x:raider.x,y:raider.y,life:5}
    raider.hit=5
    raider.hp=Math.max(0,raider.hp-(f.ship.modules?.includes('battery')?2:1))
  }
  if(raider.hp && d>prey.r+raider.r) return null
  f.traffic.splice(f.traffic.indexOf(raider),1)
  f.nextRaid=f.tick+420
  if(raider.hp){
    prey.hit=45
    prey.phase=2-Math.min(prey.phase,2-prey.phase)
    return {text:prey.name+' lost its cargo to Blackwake.'}
  }
  f.runs++
  return {text:prey.name+' protected · +18 CR',credits:18,units:1}
}

function inReach(p,port){return distance(p,port)<=port.r+p.r+40}

// A field borrows the port's depot. Only the cargo physically aboard
// belongs in its save, never a second copy of the port's inventory.
export function bindDepot(field,stock,preferred=''){
  if(!Object.hasOwn(field,'stock')){
    Object.defineProperties(field,{
      stock:{value:stock,writable:true},
      preferred:{value:preferred,writable:true}
    })
  }else{
    field.stock=stock
    field.preferred=preferred
  }
}

const ores=['ferrite','copper','silica','gas','jewel']
function available(f){
  if(!f.stock) return
  if(ores.includes(f.preferred) && f.stock[f.preferred]>0) return f.preferred
  return ores.find(key=>f.stock[key]>0)
}
const canRefine=key=>key!=='gas' && key!=='jewel'
function freightGoal(f){
  let goal=null,best=Infinity
  for(const port of f.ports){
    if(f.cargo){
      if(port.kind==='refinery' && canRefine(f.mineral) && !f.refined && inReach(f.ship,port)) return port
      continue
    }
    if(port.kind!=='mine' || port.ready>f.tick) continue
    const d=distance(f.ship,port)
    if(d<best){goal=port;best=d}
  }
  return f.cargo?f.ports[0]:goal
}

function freight(f){
  const port=freightGoal(f)
  if(!port || !inReach(f.ship,port)) return null
  if(port.kind==='mine'){
    const key=available(f)
    if(!key) return null
    const modules=f.ship.modules
    const capacity=Math.floor(f.ship.capacity/24)+2*(modules?.filter(k=>k==='cargo').length||0)
    const deep=port!==f.ports[1] && port!==f.ports[2]
    f.cargo=Math.min(capacity+Number(deep),f.stock[key])
    f.stock[key]-=f.cargo
    f.mineral=key
    f.refined=!!modules?.includes('refinery') && canRefine(key)
    port.ready=f.tick+900
    return {text:port.name+' · '+f.cargo+' '+key+(f.refined?' refined aboard':' loaded')}
  }
  if(port.kind==='refinery'){
    f.refined=true
    return {text:port.name+' · '+f.cargo+' '+(f.mineral||'ferrite')+' refined'}
  }
  const ore=f.cargo,mineral=f.mineral||'ferrite',refined=f.refined
  const credits=ore*(refined?9:5)
  f.runs++
  f.cargo=0
  f.refined=false
  f.mineral=null
  return {text:ore+' '+mineral+' delivered · +'+credits+' CR',ore,mineral,refined,credits}
}

// Rescue lanes are already clear of rocks. Keep the casualty near the
// mine, outside the exchange's unloading radius and the parent bay.
function distress(f){
  const haulers=f.traffic.filter(n=>n.kind==='hauler')
  const casualty=haulers[(f.runs+1+(f.seed>>>5))%haulers.length]
  casualty.phase=.08
  position(casualty,f.ports)
  casualty.disabled=true
}

// Older saves ran patrol at all depths beyond the first. Preserve the
// traffic's positions and any raid still underway on a patrol layer.
function prepareMission(f){
  if(f.mission) return
  f.mission=missionKind(f.level)
  if(f.mission==='patrol') return
  f.traffic=f.traffic.filter(n=>n.kind!=='raider')
  f.shot=null
  if(f.mission==='recovery'){
    f.core=null
    distress(f)
  }
}

function recoveryGoal(f){
  return f.core?f.ports[0]:f.traffic.find(n=>n.disabled)
}

function recover(f){
  const goal=recoveryGoal(f)
  if(!inReach(f.ship,goal)) return null
  if(!f.core){
    f.core=goal.name
    goal.disabled=false
    return {text:f.core+' · Drive core recovered'}
  }
  const text=f.core+' core delivered · +24 CR'
  f.core=null
  f.runs++
  distress(f)
  return {text,credits:24,units:1}
}

// Shipments use the sector watch. Avoid advancing the real economy here:
// the host settles a protection or loss by the unique manifest ID.
const escortReach=190, gunReach=295, checkTicks=66
const batteryRange=f=>f.ship.modules?.includes('battery')?440:gunReach

function locateCargo(f,c){
  const n=c.pilot
  n.phase=c.inbound?c.progress:1+c.progress
  position(n,f.ports)
  if(c.attacker){
    // Attack from the outer side of the lane. In the last quarter of
    // the watch the raider is alongside and can take the cargo.
    const a=c.attacker, bearing=Math.atan2(n.y,n.x)
    const d=54+Math.max(0,.76-c.progress)*1800
    a.x=n.x+d*Math.cos(bearing)
    a.y=n.y+d*Math.sin(bearing)
    a.angle=bearing+Math.PI
  }
}

export function setTraffic(f,shipment,region){
  prepareMission(f)
  f.region=region
  if(f.convoy===undefined){
    f.traffic=f.traffic.filter(n=>n.kind!=='raider')
    f.shot=null
  }
  if(!shipment){
    f.convoy=null
    return
  }
  let c=f.convoy
  if(!c || c.id!==shipment.id){
    // Keep the approach away from the spawn point. Each trip uses an
    // existing clear mine corridor, including its local bends and bearing.
    const mines=[]
    for(let i=1;i<f.ports.length;i++){
      const p=f.ports[i]
      if(p.kind==='mine' && p.x<=0 && distance(p,shipOrigin)<2900 &&
        laneDistance(shipOrigin,p,f.ports[0])>gunReach+10) mines.push(i)
    }
    let key=f.seed
    for(const ch of String(shipment.id)) key=(Math.imul(key,31)+ch.charCodeAt(0))>>>0
    const from=mines.length?mines[key%mines.length]:2
    const pilot={kind:'hauler',from,r:36,color:'#ffd593',name:shipment.captain,hit:0}
    c=f.convoy={id:shipment.id,pilot,from:shipment.from,to:shipment.to,
      inbound:region?.name===shipment.to,cargo:shipment.cargo,progress:0,contact:0}
    f.shot=null
  }
  c.mineral=shipment.mineral||'ore'
  c.seconds=shipment.seconds
  if(shipment.protected) c.protected=true
  if(c.protected || c.missed || !shipment.threat || f.mission!=='patrol') c.attacker=null
  else c.attacker??={kind:'raider',name:'Blackwake',r:23,hp:36,hit:0}
  if(Number.isFinite(shipment.progress)) c.progress=clamp(shipment.progress,0,1)
  locateCargo(f,c)
}

function intervene(f,c,input){
  if(c.protected || c.missed) return null
  const a=c.attacker, pilot=c.pilot
  if(a?.hit) a.hit--
  if(pilot.hit) pilot.hit--
  const shot=a && distance(f.ship,a)<=batteryRange(f)
  const near=distance(f.ship,pilot)<=escortReach
  if(input.action && (shot || near)){
    if(shot){
      f.shot={x:a.x,y:a.y,life:5}
      a.hit=5
      a.hp=Math.max(0,a.hp-(f.ship.modules?.includes('battery')?2:1))
    }else{
      pilot.hit=4
      c.contact++
    }
  }else c.contact=Math.max(0,c.contact-1)
  if(c.contact>=checkTicks || a?.hp===0){
    c.protected=true
    c.attacker=null
    f.runs++
    return {protectedId:c.id,text:pilot.name+' · '+c.cargo+' '+c.mineral+' secured for '+c.to}
  }
  if(a && c.progress>=.76){
    c.missed=true
    c.attacker=null
    pilot.hit=45
    return {missedId:c.id,text:'Blackwake seized '+pilot.name+'’s cargo for '+c.to+'.'}
  }
  return null
}

function escortGuide(f){
  const c=f.convoy
  if(!c) return {goal:null,verb:'Patrol',title:'Awaiting a convoy',
    hint:'Open Stars (X) to check your supply routes.'}
  const n=c.pilot, cargo=c.cargo+' '+c.mineral+' → '+c.to
  if(c.protected || c.missed)
    return {goal:n,verb:'Patrol',title:n.name+(c.missed?' · Shipment lost':' · Cargo secured'),
      hint:'Next watch in '+(c.seconds??Math.ceil((1-c.progress)*40))+'s'}
  const shot=c.attacker && distance(f.ship,c.attacker)<=batteryRange(f)
  const near=distance(f.ship,n)<=escortReach
  if(shot) return {goal:c.attacker,verb:'Fire',title:'Defend '+n.name,
    hint:'Hold Space or Fire to intercept Blackwake.'}
  const duty=c.attacker?'Shield':'Escort'
  return {goal:n,verb:duty,title:duty+' '+n.name,hint:near?
    'Hold Space or '+duty+' alongside · '+Math.floor(100*c.contact/checkTicks)+'%':
    cargo+' · Close to '+escortReach+' m.'}
}

export function flyField(field,input={}){
  prepareMission(field)
  field.tick++
  drift(field,input)
  if(field.shot && --field.shot.life<=0) field.shot=null
  for(const rock of field.rocks) if(rock.hit) rock.hit--
  let raider
  for(const n of field.traffic){
    if(n.hit) n.hit--
    if(n.disabled) continue
    if(n.kind==='raider'){raider=n;continue}
    n.phase=(n.phase+dt*(n.kind==='hauler'?68:100)/distance(field.ports[n.from],field.ports[0]))%2
    position(n,field.ports)
  }
  if(field.convoy){
    const c=field.convoy
    c.progress=Math.min(1,c.progress+dt/40)
    locateCargo(field,c)
  }
  if(field.mission==='freight') return input.action?freight(field):null
  if(field.mission==='recovery') return input.action?recover(field):null
  if(field.convoy!==undefined) return field.convoy?intervene(field,field.convoy,input):null
  if(raider) return patrol(field,raider,input)
  if(field.tick>=field.nextRaid) launchRaid(field)
  return null
}

export function fieldGuide(f){
  prepareMission(f)
  if(f.mission==='recovery'){
    const goal=recoveryGoal(f), close=inReach(f.ship,goal)
    if(f.core) return {goal,verb:'Deliver',title:'Return to '+goal.name,
      hint:close?'Press Space or Deliver to hand over the core.':'Bring '+f.core+'’s drive core to the exchange.'}
    return {goal,verb:'Salvage',title:'Reach '+goal.name,
      hint:close?'Press Space or Salvage to recover the drive core.':'Follow the disabled hauler’s amber beacon.'}
  }
  if(f.mission==='patrol'){
    if(f.convoy!==undefined) return escortGuide(f)
    const goal=f.traffic.find(n=>n.kind==='raider')
    if(!goal) return {goal:f.ports[0],verb:'Patrol',title:'Patrol the lanes',hint:'Next convoy in '+Math.ceil((f.nextRaid-f.tick)*dt)+'s'}
    const prey=f.traffic.find(n=>n.from===goal.target)
    const close=distance(f.ship,goal)<=reach
    return {goal,title:'Protect '+prey.name,verb:'Fire',hint:close?'Hold Space or Fire to repel Blackwake.':'Close to '+reach+' m to fire.'}
  }
  const goal=freightGoal(f)
  if(!goal) return {goal:null,verb:'Wait',title:'Mines reloading',hint:'Stay close for the next shipment.'}
  const close=inReach(f.ship,goal)
  if(goal.kind==='mine'){
    const key=available(f)
    if(!key) return {goal,verb:'Wait',title:'Waiting for miners',
      hint:'Check the depot on Stars (X) or undock to mine by hand.'}
    return {goal,verb:'Load',title:'Load '+key+' at '+goal.name,
      hint:close?'Press Space or Load for '+key+'.':'Fly into the port to load '+key+'.'}
  }
  const load=f.cargo+' '+(f.mineral||'ferrite')
  if(goal.kind==='refinery') return {goal,verb:'Refine',title:'Refine '+load,hint:'Press Space or Refine for a premium.'}
  return {goal,verb:'Unload',title:'Deliver to '+goal.name,
    hint:close?'Press Space or Unload for '+load+'.':f.refined || !canRefine(f.mineral)?
      'Carry '+load+' to the exchange.':'Stop at a forge for a higher fee.'}
}
