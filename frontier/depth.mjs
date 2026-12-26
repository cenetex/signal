// The mine is an intake on the rim of a much deeper station. These two
// layers have no bodies, contacts or collision shapes in the flight model.
import { warshipImage } from './armada.mjs'
import { stamp } from './assembly.mjs'

const shadow='#070f1d', flank='#101c30', deck='#23344b', steel='#354961'
const brass='#715244', amber='#ffb36d', ice='#87dce9'
const sides=[-1,1]

function image(w,h) {
  const canvas=document.createElement('canvas')
  canvas.width=w
  canvas.height=h
  return canvas.getContext('2d')
}
function block(c,x,y,w,h,color){
  c.fillStyle=color
  c.fillRect(x-w/2,y-h/2,w,h)
}

// A run of equal-height cells becomes one plate, looking down on the
// roof, one shadowed flank and a narrow, illuminated leading edge.
function plate(c,x,y,w,h,z,color){
  block(c,x-z/2,y+z/2,w+z+2,h+z+2,shadow)
  block(c,x-z/2,y,w+z,h,flank)
  block(c,x,y,w,h,color)
  block(c,x,y-h/2+1,w,2,'#b8eff32b')
  block(c,x+w/2-1,y,2,h,'#b8eff320')
}

function refinery(){
  const c=image(1080,960)
  c.translate(960,480)
  // Hexagonal districts flank a freight lane. Leave a clear central
  // channel beneath the tugs and two berths for moving crane heads.
  const pitch=64, row=pitch*Math.sqrt(3)/2
  for(const sign of sides){
    for(let n=0;n<7;n++){
      const y=sign*(88+n*row)
      const start=[0,1,2,3,4,5,5][n]
      const end=[12,12,10,9,9,8,7][n]
      for(let i=start;i<=end;i++){
        const x=-122-(i+(n%2)*.5)*pitch
        const kind=!n&&i%3===0?'refinery':
          i===start?'drill':i===end?'slipway':
          ['workshop','frame','hangar','cargo','hub'][(i*3+n)%5]
        c.drawImage(stamp(kind),x-37,y-37,74,74)
      }
    }
    block(c,-487,sign*36,904,10,deck)
    block(c,-487,sign*29,904,3,steel)
    for(let i=0;i<=12;i++) block(c,-122-i*pitch,sign*23,11,2,i%3?ice:amber)
  }
  for(let i=0;i<4;i++){
    const x=-224-i*222
    plate(c,x,0,24,102,9,deck)
    for(let j=-4;j<=4;j++) block(c,x,9*j,12,4,j===0?brass:steel)
  }
  c.drawImage(stamp('hub'),-98,-98,196,196)
  // Dim the same tiles under the flight plane, leaving activity lights
  // on the top pass legible even at low zoom.
  c.globalCompositeOperation='source-atop'
  block(c,-420,0,1080,960,'#07172ab6')
  return c.canvas
}

// Bake the actual parent hull at low contrast. Keeping this separate from
// the active fleet cache prevents competing scale layers evicting each other.
let port, distant
function silhouette(level){
  if(distant?.level===level) return distant.image
  const hull=warshipImage({level,capacity:96,flag:3,color:'#65cfff'})
  const span=Math.ceil(1360*hull.height/hull.width)
  const c=image(1360,span)
  c.drawImage(hull,0,0,1360,span)
  c.globalCompositeOperation='source-atop'
  block(c,680,span/2,1360,span,'#07172abc')
  distant={level,image:c.canvas}
  return c.canvas
}

function crossing(c,camera,t,level,seed){
  const {x,y,width,height,zoom}=camera
  const z=zoom/(level===0?1.55:.8)
  const phase=(seed%31)*.2+t*.07
  const span=Math.min(1110,Math.max(624,width*.7))*Math.sqrt(z)
  const left=.78*width-x*.29*z+Math.sin(phase)*span*.08
  const top=.24*height-y*.29*z+Math.cos(phase)*span*.025
  if(left+span<0 || left-span>width || top+span*.5<0 || top-span*.5>height) return
  c.save()
  c.translate(left,top)
  c.rotate(-.29)
  c.scale(span/1700,span/1700)
  c.globalAlpha=.55
  const hull=silhouette(level+2), rim=850*hull.height/hull.width
  c.drawImage(hull,-850,-rim,1700,2*rim)
  for(const side of sides){
    // Tiny formations trace the upper and lower rims. Keep highlights
    // cooler than the active docking cues on the flight plane.
    for(let i=0;i<6;i++) {
      const u=((i*268+t*22)%1608-804)*side
      const v=side*(rim+11*Math.sin(i*4))
      block(c,u,v,12,4,'#578696')
      block(c,u+side*6,v,3,3,ice)
      block(c,u-side*15,v,20,2,'#63b3df55')
    }
  }
  for(let i=-1;i<=1;i++){
    const length=130+26*Math.sin(t*3+i)
    for(let j=0;j<6;j++) block(c,-788-length*(j+.5)/6,i*62,length/6+1,
      (6-j)*5,j<2?'#3b9cc674':'#3b9cc635')
  }
  c.restore()
}

export function depth(c,camera,now,level=0,seed=0){
  const region=camera.region||camera.field?.region
  if(region) district(c,camera,now,region)
  crossing(c,camera,now,level,seed)
  const {x,y,width,height,zoom}=camera
  const z=zoom*(level===0?1:1.8)
  const u=width/2-x*zoom*.91, v=height/2-y*zoom*.91
  if(u+270*z<0 || u-1100*z>width || v+800*z<0 || v-800*z>height) return
  c.save()
  c.translate(u,v)
  c.rotate(-.28)
  c.scale(z,z)
  c.globalAlpha=region?.kind==='ruin'?.26:region?.kind==='frontier'?.42:.76
  c.drawImage(port??=refinery(),-960,-480)
  const industry=region?.industry
  if(industry && region.kind!=='ruin') activity(c,industry,now)
  const lighters=region?.kind==='ruin'?0:region?.kind==='frontier'?2:8
  for(const side of sides) for(let j=0;j<lighters;j++){
    const p=(j*.125+now*.038)%1
    const x=-86-835*(side>0?p:1-p)
    c.globalAlpha=Math.min(1,p*8,(1-p)*8)*.78
    block(c,x,11*side,11,4,steel)
    block(c,x+5*side,11*side,3,2,side>0?ice:amber)
  }
  c.restore()
}

// Register lights and conveyor pallets over the smelters already baked
// into the station. One moving head per side tracks the current order.
function activity(c,industry,t){
  const live=industry.active && !/needs |awaiting/i.test(industry.stage)
  const progress=Math.min(1,Math.max(0,industry.progress||0))
  for(const side of sides){
    for(let i=0;i<13;i+=3){
      const x=-122-i*64, y=side*88
      for(let j=-2;j<=2;j++){
        c.globalAlpha=live?.76+.16*Math.sin(t*4+i+j):.65
        block(c,x,y+j*7,30,3,live?(j%2?'#ffa345':'#ffe999'):flank)
      }
    }
    c.globalAlpha=.9
    const y=side*33
    for(let i=0;i<18;i++){
      const f=(i+(live?t*1.6%1:0))/18
      block(c,-84-f*810,y,14,6,f<progress?ice:steel)
    }
    if(progress || live){
      const x=-84-progress*810
      plate(c,x,y,11,28,3,live?steel:brass)
      block(c,x,y,5,18,live?ice:amber)
    }
  }
}

// The district below the working deck reflects the active port. The same
// geometry follows the tug all the way down, on its own parallax plane.
function district(c,camera,t,region){
  const {kind,seed,color}=region
  const {width,height,x,y,zoom}=camera
  const z=Math.sqrt(zoom)
  c.save()
  c.translate(.42*width-x*.16*z,.3*height-y*.16*z)
  c.rotate(-.19+((seed||0)%7-3)*.11)
  c.scale(z,z)
  c.globalAlpha=kind==='industrial'?.25:.34
  if(kind==='dragon'){
    // A procession of overlapping armour plates behind the fleet.
    // Tail vanes trail the head with a propagation delay along the spine.
    const head=110+130*Math.sin(t*.055)
    const wave=i=>49*Math.sin(t*.63-i*.3)
    for(let i=25;i>=0;i--){
      const u=head-i*28, v=wave(i), h=95-3*i
      for(const s of sides){
        const wing=i>=3 && i<10?(10-i)*26:18
        plate(c,u-8,v+s*(h+wing)/2,20,wing,6,'#532638')
        block(c,u-8,v+s*(h*.5+wing),20,3,'#e56f54')
      }
      c.drawImage(stamp(i?'battery':'bridge'),u-h/2,v-h/2,h,h)
      block(c,u-7,v,7,h*.77,'#913c43')
    }
    for(const s of sides){
      plate(c,head-10,wave(0)+s*39,116,13,5,'#733043')
      block(c,head+17,wave(0)+s*30,21,7,'#ffc171')
    }
    plate(c,head+31,wave(0),61,47,8,'#6d3440')
  }else if(kind==='ruin'){
    for(let i=0;i<19;i++){
      c.save()
      c.translate(42*i-437,((i*73)%186)-93)
      c.rotate(i*2.33+t*.006)
      const r=42-i
      c.drawImage(stamp(i%3?'frame':'workshop'),-r,-r,2*r,2*r)
      if(i%4===0) block(c,-14,0,8,5,amber)
      c.restore()
    }
  }else if(kind==='industrial'){
    for(let row=-1;row<=1;row++){
      for(let i=0;i<16;i++){
        const x=58*(i-8+Math.abs(row)*.5), y=row*50
        c.drawImage(stamp((i+row)%3?'cargo':'refinery'),x-33.5,y-33.5,67,67)
      }
    }
  }else if(kind==='occupied'){
    // Marching ranks of angular patrol craft under faction banners.
    for(let i=0;i<6;i++){
      const u=((i*156+t*35)%936)-488
      for(const s of sides){
        for(let j=0;j<3;j++){
          const v=s*(28+29*j)
          plate(c,u-j*28,v,61,17,4,steel)
          block(c,u-j*28+30,v,20,8,color)
          block(c,u-j*28-40,v,21,3,ice)
        }
      }
    }
  }else{
    // Sparse survey pylons on the edge of settled space.
    for(const u of [-250,225]){
      for(let j=-2;j<=2;j++){
        const x=u+18*(j&1)
        c.drawImage(stamp(j?'frame':'hub'),x-19,j*31-19,38,38)
      }
      block(c,u,-75,6,6,ice)
    }
  }
  c.restore()
}
