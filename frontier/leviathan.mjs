// Private vessels keep their exact layout. Scheduled flights carry larger
// municipal decks, assembled from the same hex cells at every scale.
import { assembly, drawAssembly } from './assembly.mjs'
import { model, project } from './cel.mjs'
import { tug } from './hulls.mjs'

const tau=Math.PI*2, ice='#99fff1', blue='#65cfff', red='#ff5571'
const both=[-1,1]
const box=(c,x,y,w,h,color)=>{
  c.fillStyle=color
  c.fillRect(x,y,w,h)
}
function glow(c,x,y,r,color){
  const g=c.createRadialGradient(x,y,0,x,y,r)
  g.addColorStop(0,color)
  g.addColorStop(1,'transparent')
  box(c,x-r,y-r,2*r,2*r,g)
}
function lamp(c,x,y,r,color){
  glow(c,x,y,r*4,color+'66')
  box(c,x-r,y-r,r*2,r*2,color)
  box(c,x-r/2,y-r/2,r,r,'#ffffff')
}

function sprite(w,h){
  const image=document.createElement('canvas')
  image.width=w*2
  image.height=h*2
  const c=image.getContext('2d')
  c.scale(2,2)
  c.translate(w/2,h/2)
  return c
}

const ships=new Map()
function miniature(c,x,y,kind,scale=1){
  if(!ships.has(kind)){
    const g=sprite(40,40)
    const faces=model(v=>{
      if(kind!=='raider') return tug(v,kind)
      // Rakers have two forward grapnels and a short, exposed reactor.
      v.box(-6,-2,-1,3,2,0,'ink')
      v.box(-5,-1,1,-2,1,1,'rose')
      v.box(-1,-1,1,2,1,1,'copper')
      v.box(0,0,2,1,0,2,'fire')
      for(const sign of both){
        v.box(-3,3*sign,0,5,3*sign,1,'slate')
        v.box(-6,4*sign,0,7,4*sign,0,'rose')
        v.set(-6,4*sign,1,'fire')
        v.box(5,3*sign,1,7,3*sign,1,'hull')
        v.set(7,2*sign,1,'rose')
      }
    })
    project(g,faces,0,2)
    ships.set(kind,g.canvas)
  }
  const r=20*scale
  c.drawImage(ships.get(kind),x-r,y-r,r*2,r*2)
}

// Each row is mirrored across the keel. Odd rows sit a half-step
// forward, so the tips of both booms stay flush as the ship grows.
const plans=new Map()
export function fleetLayout(v){
  if(v.layout?.length) return v.layout
  const level=v.level||1
  const size=v.capacity===192?2:v.capacity===96?1:0
  const style=(Math.imul(level,0x9e3779b9)>>>30)^(v.flag&3)
  const key=[level===1,size,style].join(':')
  if(plans.has(key)) return plans.get(key)
  const heavy=level>1
  const r=(heavy?6:4)+size
  const layout=[]
  function row(y,from,to,part){
    for(let x=from;x<=to;x++){
      const kind=part(x)
      if(!kind) continue
      layout.push({x,y,kind})
      if(y) layout.push({x,y:-y,kind})
    }
  }
  // A through hangar down the centre, with a command island at the bow.
  row(0,-r,r,x=>x===-r?'drive':x===r?'bridge':
    x===0?'hangar':Math.abs(x)>r-3?'frame':x%2?'cargo':'workshop')
  row(1,-r,r-1,x=>x===-r?'drive':x===r-1?(heavy?'battery':'mining'):
    x===-r+1?'refinery':x===r-2?'frame':'hangar')
  // Alternating flared engine banks, split prows and recessed waists.
  row(2,-r+1,r-1,x=>{
    if(x===-r+1) return style&1?'drive+':'drive'
    if(x===r-1) return heavy?'battery':style&2?'cargo':null
    if(!x && style&1) return null
    if(Math.abs(x)===2) return heavy?'battery':'cargo'
    return (x+style)%3?'frame':'workshop'
  })
  if(heavy||size===2){
    row(3,-r+1,r-2,x=>{
      if(x===-r+1) return 'drive'
      if(x===r-2) return 'battery'
      if(style!==2 && Math.abs(x)<2) return null
      return x<0?'cargo':x%2?'battery':'frame'
    })
    if(heavy && style&2) row(4,-r+2,-2,x=>x===-r+2?'drive+':'frame')
  }
  plans.set(key,layout)
  return layout
}

// A pulse travels along the six edges of each transverse jump coil.
function coil(c,x,r,t,jumping){
  const vertices=[]
  for(let i=0;i<6;i++){
    const a=i*tau/6
    vertices.push([x+r*.31*Math.sin(a),r*(Math.cos(a)-.24*Math.sin(a))])
  }
  c.beginPath()
  c.moveTo(...vertices[0])
  for(let i=1;i<6;i++) c.lineTo(...vertices[i])
  c.closePath()
  c.strokeStyle='#0a1b31'
  c.lineWidth=15
  c.stroke()
  c.strokeStyle=jumping?ice:'#57bbdda8'
  c.lineWidth=5
  c.stroke()
  const p=t*(jumping?.9:.14)%1
  for(let i=0;i<6;i++){
    const [u,v]=vertices[i], [a,b]=vertices[(i+1)%6]
    lamp(c,u+p*(a-u),v+p*(b-v),jumping?8:4,ice)
    box(c,u-6,v-6,12,12,blue)
  }
}

function wake(c,a,t,jumping){
  if(jumping){
    // Streaks stream behind the bubble. They converge at the prow.
    for(let i=1;i<96;i++){
      const p=(t*(1.2+(i%7)*.08)+i*.617)%1
      const y=(i%2?1:-1)*(90+i*3)*(1+p*1.3)
      box(c,900-2200*p,y,30+(i%8)*28,1+i%4,i%3?'#77bcff68':'#d3fffcad')
    }
    for(let i=0;i<4;i++){
      const p=(i/4+t*.84)%1
      c.beginPath()
      c.ellipse(0,0,a.width*.47+p*185,a.radius+p*180,0,0,tau)
      c.strokeStyle='rgba(135,239,255,'+(.34*(1-p))+')'
      c.lineWidth=3+12*p
      c.stroke()
    }
  }
}

function gate(c,t,waiting){
  // Directional landing lights point inward. Keep the centre free so the
  // pilot remains legible once the tug locks to the deck.
  const tint=waiting?ice:'#ffcd70'
  for(const sign of both){
    for(let i=0;i<4;i++){
      const x=sign*(66+i*25+24*(1-t*1.4%1))
      for(let j=-2;j<=2;j++) box(c,x+sign*5*Math.abs(j)-3,5*j-3,6,6,tint)
    }
    for(const side of both){
      lamp(c,sign*44,side*44,3,tint)
      box(c,sign*31-12,side*39-2,24,4,tint)
      box(c,side*39-2,sign*31-12,4,24,tint)
    }
  }
  c.beginPath()
  c.arc(0,0,waiting?30+Math.cos(t*4)*4:31,0,tau)
  c.lineWidth=3
  c.strokeStyle=tint
  c.stroke()
}

function escort(c,x,y,angle,hostile,hit){
  c.save()
  c.translate(x,y)
  c.rotate(angle)
  const color=hostile?red:ice
  glow(c,0,0,43,hostile?'#ff17399c':'#28cddd47')
  box(c,-45,-2,32,4,color)
  box(c,-36,-1,22,2,'#ffffff')
  miniature(c,0,0,hostile?'raider':'finch',hostile?1.55:1.3)
  if(hostile) {
    for(const sign of both) lamp(c,16,sign*11,3,red)
    if(hit>0){
      c.globalAlpha=Math.min(1,hit)
      glow(c,0,0,56,'#ffb64a')
      box(c,-6,-6,12,12,'#ffffff')
    }
  }
  c.restore()
}

// A hull in its cradle has no passengers, exhaust, or patrol screen.
export function carrierImage(yard){
  return assembly(fleetLayout(yard),yard.color).image
}

export function convoy(c,v,t){
  const layout=fleetLayout(v)
  const width=v.layout?.length?1224:v.capacity===192?1560:v.capacity===96?1390:1224
  const radius=width*.27
  const jumping=v.phase==='warp'
  c.save()
  c.translate(v.x,v.y)
  wake(c,{width,radius},t,jumping)
  drawAssembly(c,layout,width,v.color,v,t)
  if(!v.layout?.length) for(const sign of both) coil(c,sign*width*.29,radius,t,jumping)
  gate(c,t,v.phase==='waiting')
  const guard=Math.min(12,v.patrol)
  for(let i=0;i<guard;i++){
    const phase=t*.19+i*tau/guard
    const dx=Math.cos(phase)*width*.54, dy=Math.sin(phase)*(radius+96)
    escort(c,dx,dy,jumping?0:Math.atan2(dx,-dy*2),false,0)
  }
  c.restore()
  for(const r of v.raiders||[])
    escort(c,r.x,r.y,Math.atan2(v.y-r.y,v.x-r.x),true,r.hit)
}
