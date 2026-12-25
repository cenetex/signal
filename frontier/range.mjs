// Each depth has its own local flight frame. Distant hulls in the sky have
// no mass here. The host owns transfer through the next ship's bay.
import { rng, placeName } from './galaxy.mjs'

const dt=1/60, tau=2*Math.PI
const clamp=(x,min,max)=>Math.min(max,Math.max(min,x))
const distance=(a,b)=>Math.hypot(a.x-b.x,a.y-b.y)
const reach=550
const missions=['recovery','freight','patrol']
export function missionKind(level){return missions[level%3]}
export function bay(){ return {x:575,y:0} }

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
  port('station',-405,80)
  port('mine',1320+Math.round(random()*155),0)
  const side=random()<.5?-1:1
  port('mine',0,side*(640+Math.round(random()*85)))
  port('refinery',-800,side*620)
  const radius=2850+Math.min(level,5)*360
  const start=random()*tau
  for(let i=0;i<5;i++){
    const a=start+tau*(i+random()*.38)/5
    const d=radius*(.68+random()*.23)
    port(i%2?'refinery':'mine',Math.round(Math.cos(a)*d),Math.round(Math.sin(a)*d))
  }
  const hub=ports[0]
  const mines=ports.filter(p=>p.kind==='mine')
  const anchor=bay()
  for(let i=0;i<200 && rocks.length<47;i++){
    const a=random()*tau, d=(.15+random()*.85)*radius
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
  const field={seed,level,ports,traffic,rocks,radius,tick:0,shot:null,cargo:0,refined:false,
    runs:0,raid:0,nextRaid:0,ship:{...ship,x:0,y:0,angle:0,vx:0,vy:0,r:65,turn:0,
      thrust:false,boost:false,braking:false,reverse:false,stopping:false,backHeld:false}}
  prepareMission(field)
  if(field.mission==='patrol') launchRaid(field)
  return field
}
const shipOrigin={x:0,y:0}

// Keep the tug's brake latch: only a new press from zero engages reverse.
// Heavier ships respond more slowly and retain their transverse velocity.
function helm(p,input){
  const inertia=1+Math.min(p.level-1,5)*.12
  const turn=input.park?0:clamp(input.turn||0,-1,1)
  p.turn+=(turn-p.turn)*.18/inertia
  if(Math.abs(p.turn)<.001) p.turn=0
  p.angle+=p.turn*2*dt/inertia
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

function drift(field,input){
  const p=field.ship
  helm(p,input)
  const d=Math.hypot(p.x,p.y)
  if(d>field.radius){
    const pull=Math.min(990,2.5*(d-field.radius))*dt/d
    p.vx-=pull*p.x
    p.vy-=pull*p.y
  }
  p.x+=p.vx*dt
  p.y+=p.vy*dt
  for(const rock of field.rocks){
    const dx=p.x-rock.x,dy=p.y-rock.y,gap=p.r+rock.r
    if(dx*dx+dy*dy>=gap*gap) continue
    const length=Math.hypot(dx,dy)
    const nx=length?dx/length:1, ny=length?dy/length:0
    p.x=rock.x+nx*gap
    p.y=rock.y+ny*gap
    const normal=Math.min(0,p.vx*nx+p.vy*ny)
    p.vx-=1.24*normal*nx
    p.vy-=1.24*normal*ny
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
    raider.hp--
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

function freightGoal(f){
  let goal=null,best=Infinity
  for(const port of f.ports){
    if(f.cargo){
      if(port.kind==='refinery' && !f.refined && inReach(f.ship,port)) return port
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
    f.cargo=(f.ship.capacity>=96?4:2)+(port===f.ports[1] || port===f.ports[2]?0:1)
    port.ready=f.tick+900
    return {text:port.name+' · '+f.cargo+' ore loaded'}
  }
  if(port.kind==='refinery'){
    f.refined=true
    return {text:port.name+' · Freight premium secured'}
  }
  const ore=f.cargo,credits=ore*(f.refined?9:5),units=ore+(f.refined?2:0)
  f.runs++
  f.cargo=0
  f.refined=false
  return {text:ore+' ore delivered · +'+credits+' CR',ore,credits,units}
}

// Rescue lanes are already clear of rocks. Keep the casualty near the
// mine, outside the exchange's unloading radius and the parent bay.
function distress(f){
  const haulers=f.traffic.filter(n=>n.kind==='hauler')
  const casualty=haulers[(f.runs+1)%haulers.length]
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
  if(field.mission==='freight') return input.action?freight(field):null
  if(field.mission==='recovery') return input.action?recover(field):null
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
    const goal=f.traffic.find(n=>n.kind==='raider')
    if(!goal) return {goal:f.ports[0],verb:'Patrol',title:'Patrol the lanes',hint:'Next convoy in '+Math.ceil((f.nextRaid-f.tick)*dt)+'s'}
    const prey=f.traffic.find(n=>n.from===goal.target)
    const close=distance(f.ship,goal)<=reach
    return {goal,title:'Protect '+prey.name,verb:'Fire',hint:close?'Hold Space or Fire to repel Blackwake.':'Close to '+reach+' m to fire.'}
  }
  const goal=freightGoal(f)
  if(!goal) return {goal:null,verb:'Wait',title:'Mines reloading',hint:'Stay close for the next shipment.'}
  const close=inReach(f.ship,goal)
  if(goal.kind==='mine') return {goal,verb:'Load',title:'Load at '+goal.name,
    hint:close?'Press Space or Load for ore.':'Fly into the port to load ore.'}
  if(goal.kind==='refinery') return {goal,verb:'Refine',title:'Refine '+f.cargo+' ore',hint:'Press Space or Refine for a premium.'}
  return {goal,verb:'Unload',title:'Deliver to '+goal.name,
    hint:close?'Press Space or Unload for '+f.cargo+' ore.':f.refined?'Carry the refined ore to the exchange.':'Stop at a forge for a higher fee.'}
}
