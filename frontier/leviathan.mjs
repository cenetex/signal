// A berth is measured in flight metres, not screen pixels. The same little
// tug blueprint is used for both the rack and the independent pilots.
import { drawAssembly } from './assembly.mjs'
import { model, project } from './cel.mjs'
import { tug } from './hulls.mjs'

const tau=Math.PI*2, ice='#99fff1', blue='#65cfff', red='#ff5571'
const ink='#081326', slate='#354763', steel='#798fa5', shell='#e3e2d4'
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

// Large runs of contiguous voxels are drawn as a single extruded plate.
// A raised surface projects towards the sunlit upper right, as in cel.
function plate(c,x,y,w,h,depth,color){
  const u=x-w/2, v=y-h/2
  c.beginPath()
  c.moveTo(u,v)
  c.lineTo(u-depth,v+depth)
  c.lineTo(u-depth,v+h+depth)
  c.lineTo(u+w-depth,v+h+depth)
  c.lineTo(u+w,v+h)
  c.lineTo(u,v+h)
  c.closePath()
  c.fillStyle=ink
  c.fill()
  box(c,u,v,w,h,color)
  box(c,u,v,w,1.6,'#ffffe777')
  box(c,u,v,1.5,h,'#fff6d535')
  box(c,u,v+h-2,w,2,'#05081855')
  box(c,u+w-2,v,2,h,'#05081844')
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

// The drive coils are circles in the transverse YZ plane. Split each at
// the hull plane so the keel masks the receding halves.
function coilPoint(x,r,a){
  const z=Math.sin(a)*r
  return [x+z*.34,Math.cos(a)*r*.94-z*.36]
}
function coil(c,x,r,front){
  const steps=80
  for(let i=0;i<=steps;i++){
    const [u,v]=coilPoint(x,r,(front?1:-1)*i*Math.PI/steps)
    const outer=Math.round(u/5)*5, edge=Math.round(v/5)*5
    const cap=i%10===0
    plate(c,outer,edge,cap?52:38,cap?30:19,7,cap?shell:front?steel:slate)
    box(c,outer-8,edge-8,16,16,ink)
    box(c,outer-4,edge-8,8,16,front?blue:'#287fa4')
    if(cap) for(const sign of both) box(c,outer+17*sign-3,edge-10,6,20,'#f89e42')
  }
}

function standard(c,x,y,flag,color){
  plate(c,x,y,64,46,6,ink)
  box(c,x-29,y-20,58,40,color)
  // Free captains, Meridian, Orison, Vigil, Blackwake.
  const design=[
    [0,14,14,14,0],[4,4,14,14,31],[14,17,21,17,14],[4,14,31,14,4],[17,10,4,10,17]
  ][flag] || [0,0,0,0,0]
  for(let j=0;j<5;j++) for(let i=0;i<5;i++)
    if(design[j]&(1<<i)) box(c,x-15+i*6,y-15+j*6,6,6,ink)
}

// Cache just the active carrier. Cargo and the moving drive are drawn over
// it, so changing the manifest never invalidates the large image.
let hull
function carrier({capacity,color,flag,owned}){
  const privateHull=!!owned
  if(hull && hull.capacity===capacity && hull.color===color && hull.flag===flag && hull.privateHull===privateHull) return hull
  const cols=capacity===192?16:capacity===48?8:12
  const rows=capacity/(cols*2)
  const w=cols*21+44, h=95+rows*30
  const radius=h+76, ring=w+145, stern=-w-362
  const width=(w+400)*2, height=(radius+48)*2
  const c=sprite(width,height)
  const berths=[], engines=[-h+30,-48,0,48,h-30]
  for(const sign of both) coil(c,ring*sign,radius,false)

  // Keel, spine, cargo-deck pressure hull, two forked armour belts.
  plate(c,0,0,2*w+528,188,24,slate)
  plate(c,0,0,2*w+76,h*2-22,24,steel)
  for(const sign of both){
    plate(c,0,sign*(h-38),2*w+358,72,16,slate)
    plate(c,0,sign*(h-24),2*w+182,38,9,shell)
    for(const side of both){
      plate(c,side*(w+84),sign*(h/2+27),118,h-36,14,steel)
      plate(c,side*(w+78),sign*(h/2+36),54,h-116,7,slate)
      for(let j=0;j<6;j++)
        plate(c,side*(w+78),sign*(79+j*11),46,7,3,'#1b2e45')
    }
    for(let i=-2;i<=2;i++){
      const x=i*w*.4
      plate(c,x,sign*h,w*.37,18,6,i===0?color:steel)
      for(let j=0;j<7;j++) box(c,x-33+10*j,sign*h-2,5,3,j===3?ice:ink)
    }
    // Offset the two radiator panels from the belt. Exposed fins catch the
    // sunlight, separating their silhouette from the line of crew windows.
    for(const side of both){
      const x=side*w*.58
      plate(c,x,sign*(h+16),104,22,5,slate)
      for(let j=-3;j<=3;j++)
        plate(c,x+j*14,sign*(h+24),9,28-4*Math.abs(j),3,j?steel:shell)
      lamp(c,x,sign*(h+34),3,sign<0?red:ice)
    }
    // Deck lockers. Numbering alternates port and starboard by row.
    const mid=sign*(60+15*rows)
    plate(c,0,mid,2*w-28,rows*30+18,7,slate)
    box(c,16-w,mid-rows*15,2*w-32,rows*30,ink)
    for(let i=0;i<cols;i++){
      const x=(i-(cols-1)*.5)*42
      for(let j=0;j<rows;j++){
        const y=sign*(75+j*30)
        plate(c,x,y,39,26,2,'#182b41')
        box(c,x-18,y-6,2,12,'#507790')
        box(c,x+15,y-4,2,8,steel)
        berths[(j*cols+i)*2+(sign>0?1:0)]={x,y}
      }
      if(i%4===0) plate(c,x-20,mid,5,rows*30+10,3,steel)
    }
    plate(c,0,sign*52,2*w-12,12,5,shell)
    for(let i=0;i<cols;i++){
      const x=(i-(cols-1)*.5)*42
      box(c,x-18,sign*52-4,23,7,i%3?steel:color)
    }
  }

  // Open launch trench between the racks. Keep the flight target centred
  // even on a tender where the forward command tower is only 250 m away.
  plate(c,0,0,2*w+266,84,8,'#0d1a2b')
  for(const sign of both){
    for(let i=68;i<w+82;i+=24)
      box(c,sign*i-7,-1,14,2,'#99fff150')
    for(const side of both)
      box(c,side>0?74:-w-72,sign*36-2,w-2,4,'#609999')
    standard(c,sign*(w-58),0,flag,color)
  }
  plate(c,0,0,118,88,8,slate)
  plate(c,0,0,96,96,4,ink)
  plate(c,0,0,78,78,1,'#153544')

  // Five independent drives and their stepped coolant exchangers.
  for(const y of engines){
    const wing=Math.abs(y)>48
    const x=stern+(wing?62:0)
    plate(c,x+108,y,224,wing?68:46,10,slate)
    plate(c,x+140,y,138,wing?56:34,8,wing?shell:steel)
    for(let j=0;j<5;j++) plate(c,x+80+j*12,y,7,26,3,ink)
    plate(c,x+161,y,24,wing?56:34,4,color)
    plate(c,x+32,y,74,wing?64:42,6,steel)
    for(let j=0;j<3;j++) plate(c,x+18+j*16,y,8,wing?66:44,4,slate)
    plate(c,x,y,18,wing?56:38,5,ink)
    box(c,x-7,y-15,9,30,ice)
  }

  // The command island has a three-deck glass nose and twin sensor spears.
  const bow=w+226
  plate(c,bow-12,0,130,242,18,slate)
  for(const sign of both){
    const y=sign*(h-34)
    plate(c,bow-22,y,140,68,10,steel)
    plate(c,bow-16,y,88,46,9,shell)
    plate(c,bow+6,y,20,46,4,color)
    plate(c,bow+71,y,90,12,3,steel)
    lamp(c,bow+119,y,4,red)
    plate(c,bow+39,sign*67,174,37,6,shell)
    plate(c,bow+56,sign*67,88,16,6,steel)
    lamp(c,bow+126,sign*67,3,ice)
    for(let j=0;j<4;j++)
      plate(c,bow-42+j*31,sign*103,25,22,7,j===1?color:steel)
  }
  plate(c,bow+38,0,160,120,18,shell)
  plate(c,bow+65,0,66,114,8,color)
  plate(c,bow+99,0,52,90,10,'#162940')
  for(let j=-3;j<=3;j++) box(c,bow+105,11*j-4,15,7,ice)
  plate(c,bow+8,0,100,78,14,steel)
  for(let j=-2;j<=2;j++) plate(c,bow+12,12*j,74,8,3,slate)
  plate(c,bow+48,0,19,70,4,color)
  // The pilot's copper wing tips become swept vanes on the large hull.
  // Keep the flag visible even when flying a borrowed standard.
  if(privateHull) for(const s of both){
    plate(c,bow+71,s*77,132,14,6,'#fd8228')
    for(let i=0;i<6;i++){
      const x=stern+117-i*24, y=s*(h+8+i*8)
      plate(c,x,y,42,23,6,i===3?shell:'#ff8e37')
    }
    for(const side of both){
      plate(c,side*w*.24,s*h,85,26,7,'#fa7426')
      plate(c,side*w*.24+22,s*h,15,26,4,shell)
    }
  }
  for(const sign of both) coil(c,ring*sign,radius,true)
  hull={capacity,color,flag,privateHull,width,height,berths,engines,radius,ring,stern,image:c.canvas}
  return hull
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
  for(const y of a.engines){
    const x=a.stern+(Math.abs(y)>48?62:0)
    const length=(jumping?490:110)*(1+.09*Math.sin(y+t*18))
    const r=jumping?29:16
    glow(c,x,y,r*4,'#3ec5ff99')
    for(let j=0;j<7;j++){
      const h=r*(7-j)/7
      box(c,x-length*(1+j)/7,y-h,length/7+1,h*2,'#4f9dffab')
      box(c,x-length*(1+j)/7,y-h*.54,length/7+1,h*1.08,j>2?blue:'#dcffff')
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
  return carrier({...yard,owned:true}).image
}

export function convoy(c,v,t){
  const a=v.layout?.length?{width:1224,radius:370,engines:[]}:carrier(v)
  const jumping=v.phase==='warp'
  c.save()
  c.translate(v.x,v.y)
  wake(c,a,t,jumping)
  if(v.layout?.length){
    drawAssembly(c,v.layout,a.width,v.color,v,t)
  }else{
    c.drawImage(a.image,-a.width/2,-a.height/2,a.width,a.height)
    const loaded=Math.min(a.berths.length,v.loaded)
    for(let i=0;i<loaded;i++){
      const {x,y}=a.berths[i]
      miniature(c,x,y,i%7===0?'gull':i%4===0?'finch':'crew',.83)
    }
    for(const sign of both){
      // Pulses chase one another around the visible arc of each coil.
      for(let i=0;i<6;i++){
        const p=(t*(jumping ? .9 : .14)+i/6)%1
        const [x,y]=coilPoint(a.ring*sign,a.radius,Math.PI*p)
        lamp(c,x,y,jumping?10:5,ice)
      }
      for(const y of a.engines){
        const x=a.stern+(Math.abs(y)>48?62:0)
        lamp(c,x-4,y+sign*9,jumping?9:5,blue)
      }
    }
  }
  gate(c,t,v.phase==='waiting')
  const guard=Math.min(12,v.patrol)
  for(let i=0;i<guard;i++){
    const phase=t*.19+i*tau/guard
    const dx=Math.cos(phase)*a.width*.54, dy=Math.sin(phase)*(a.radius+96)
    escort(c,dx,dy,jumping?0:Math.atan2(dx,-dy*2),false,0)
  }
  c.restore()
  for(const r of v.raiders||[])
    escort(c,r.x,r.y,Math.atan2(v.y-r.y,v.x-r.x),true,r.hit)
}
