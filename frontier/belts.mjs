// The same pilot works in every belt. Keep each system's cargo and asteroid
// damage at its own coordinates. Only wallet, fitting and relationships travel.
import { createWorld, addPlayer } from './sim.mjs'
import { rng } from './galaxy.mjs'

export function belt(g,s){
  const seed=(g.seed+Math.imul(s.id,737))>>>0, random=rng(seed)
  const field=createWorld(seed)
  field.stations.length=1
  delete field.line
  field.stations[0].name=s.name+' Anchorage'
  field.tint=s.color
  field.npcs=s.pop?[field.npcs[1]]:[]
  if(field.npcs.length) field.npcs[0].name=s.captain
  field.sites=[]
  field.need=0
  const ship=addPlayer(field,'local','Kestrel')
  // A clear approach from the first seam to the dock is common to every
  // arrival. The other seams belong to the star, not to a visit or watch.
  const angle=random()*Math.PI*2
  const rocks=field.rocks
  field.rocks=[rocks[0]]
  if(g.address && s.specialty) {
    scatter(field,rocks,s.specialty,seed,random)
  } else for(const a of rocks.slice(1)){
    const theta=random()*Math.PI*2
    const radius=230+random()*650
    a.x=radius*Math.cos(theta)
    a.y=radius*Math.sin(theta)
    if(a.x>0 && a.x<440 && Math.abs(a.y)<125) continue
    if(field.rocks.some(b=>Math.hypot(b.x-a.x,b.y-a.y)<a.r+b.r+22))continue
    field.rocks.push(a)
  }
  for(const obj of [...field.rocks,ship,...(g.address?field.npcs:[])]){
    const {x,y}=obj
    obj.x=x*Math.cos(angle)-y*Math.sin(angle)
    obj.y=x*Math.sin(angle)+y*Math.cos(angle)
  }
  ship.angle=angle
  return field
}

export function carry(p,to){
  Object.assign(to,{credits:p.credits,name:p.name,bonds:p.bonds,fit:p.fit,hull:p.hull,
    beam:null,tow:null,pressed:false,vx:0,vy:0,boost:false,thrust:false,reverse:false,
    turn:0,braking:false,grace:105})
}

// Keep the initial seam in the cutter's sightline. All later rocks follow
// local geology. Ship, tow and navigation distances remain in world units.
function scatter(field,rocks,specialty,seed,random){
  const tau=Math.PI*2
  const phase=random()*tau
  const bodies=field.rocks
  const anchor=field.npcs[0]
  const metal=specialty==='Metalworks'
  const ice=specialty==='Observatory'
  const core=specialty==='Core foundry'
  const limit=metal?28:core?24:ice?21:18
  bodies[0].id='r'+seed+'-0'
  for(const rock of rocks.slice(1,limit)){
    const r=Math.floor(metal?36+random()*29:core?31+random()*16:16+random()*22)
    for(let trial=0;trial<10;trial++){
      const f=random()
      let theta,radius
      if(metal){
        // Two dense rings of massive, slower cuts.
        theta=f*tau
        radius=(random()<.36?295:590)+random()*94
      } else if(ice){
        // Opposite arms of a spiral.
        theta=phase+f*4.5+(trial+field.rocks.length)%2*Math.PI
        radius=235+f*580
      } else if(core){
        // Six narrow spokes fan out around the core.
        theta=phase+Math.floor(random()*6)*tau/6+(random()-.5)*.09
        radius=255+f*585
      } else {
        // Light shoals sheltering broad open channels.
        theta=phase+Math.floor(random()*3)*tau/3+(random()-.5)*.68
        radius=255+f*420
      }
      const x=radius*Math.cos(theta),y=radius*Math.sin(theta)
      if(x>0 && x<450 && Math.abs(y)<r+102) continue
      if(anchor && Math.hypot(x-anchor.x,y-anchor.y)<r+anchor.r+40) continue
      if(bodies.some(b=>Math.hypot(x-b.x,y-b.y)<r+b.r+23)) continue
      const hp=Math.round(r*2.4)
      Object.assign(rock,{id:'r'+seed+'-'+bodies.length,x,y,r,hp,maxHp:hp})
      bodies.push(rock)
      break
    }
  }
}
