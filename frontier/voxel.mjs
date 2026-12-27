// Solids live on a cubic lattice. Omit interior faces, then project the
// visible shell onto a small reusable canvas, in order of camera depth.
const TAU=2*Math.PI
const clamp=(x,lo,hi)=>Math.max(lo,Math.min(x,hi))
const index=(x,y,z)=>x+32*y+1024*z
const directions=[[1,0,0],[-1,0,0],[0,1,0],[0,-1,0],[0,0,1],[0,0,-1]]
const geology=new Map(), sprites=new Map()

function noise(x,y,z,seed) {
  let h=Math.imul(x,73856093)^Math.imul(y,19349663)^Math.imul(z,83492791)^Math.imul(seed,2654435761)
  h=Math.imul(h^(h>>>16),0x7feb352d)
  h=Math.imul(h^(h>>>15),0x846ca68b)
  return ((h^(h>>>16))>>>0)/4294967296
}

export function boulder(seed, ore=false) {
  const radius=ore?1.65:4.25+seed%3*0.34
  const size=Math.ceil(radius), cells=new Map()
  const phase=TAU*noise(1,2,3,seed)
  for(let z=-size;z<=size;z++) for(let y=-size;y<=size;y++) for(let x=-size;x<=size;x++) {
    const grit=noise(x,y,z,seed)
    const stratum=Math.sin(phase+x*0.88+z*0.64)+Math.cos(phase+y*0.97-x*0.49)
    const extent=radius+0.23*stratum+0.78*(grit-0.5)
    const dist=Math.hypot(x,y,z)
    if(dist>extent || dist+0.1>radius+0.48) continue
    // A diagonal seam continues through the core, with scattered inclusions.
    const vein=y+0.58*x+0.45*z+0.6*Math.sin(phase+x*0.9)+0.4*Math.cos(z)
    const metal=ore || Math.abs(vein)<0.58 || (grit>0.93 && Math.abs(vein)<1.9)
    cells.set(index(x,y,z),{x,y,z,metal,grit,dist,faces:[]})
  }
  return surface(cells,radius)
}

function surface(cells,radius) {
  for(const cell of cells.values()) {
    const {x,y,z}=cell
    for(let f=0;f<6;f++) {
      const [dx,dy,dz]=directions[f]
      if(cells.has(index(x+dx,y+dy,z+dz))) continue
      let shade=0
      for(const [i,j,k] of directions) {
        if(i*dx+j*dy+k*dz===0 && cells.has(index(x+dx+i,y+dy+j,z+dz+k))) shade++
      }
      cell.faces.push({f,shade})
    }
  }
  return {radius,cells,shell:[...cells.values()].filter(cell=>cell.faces.length)}
}

function bounded(map,id,capacity,make) {
  if(map.has(id)) return map.get(id)
  if(map.size>=capacity) map.delete(map.keys().next().value)
  const entry=make()
  map.set(id,entry)
  return entry
}

const stone=['#111522','#1b2334','#2b3549','#3f4d66','#596982','#788ba0','#a0b0bd','#ced7d8','#edf1e7']
const iron=['#59202a','#913320','#b74822','#dc6028','#fa8734','#ffad4e','#ffcc73','#ffe4a1','#fff7ce']
// Keep geometry shared by texture variants. Copper forms branching veins,
// silica grows in columns and geodes expose a ring of bright facets.
const veins={
  ferrite:['#451622','#711f2a','#9d2b2a','#c53b2e','#e6593e','#fc7650','#ff9a75','#fac6a7','#fff3cc'],
  copper:['#56311e','#884b22','#ac6121','#d98225','#f9a333','#ffbf47','#ffd874','#ffeb9b','#fffbd9'],
  silica:['#122b58','#154580','#1b65ab','#258bcf','#31adf4','#5cceff','#86f4ff','#beffff','#eeffff'],
  gas:['#29205d','#49318a','#6445b7','#825dda','#a577f6','#ba99ff','#ddbdff','#f8e5ff','#fffcff'],
  jewel:['#541044','#862463','#ab2483','#cb349a','#e94cb3','#fc71c7','#ff9fdf','#facffd','#fffbff']
}
function seam(cell,mineral,radius) {
  if(cell.hot || radius<2) return true
  if(mineral==='silica') return (cell.x+2*cell.z)%5===0
  if(mineral==='copper') return cell.metal || cell.z===-2 && cell.grit>.35
  if(mineral==='jewel') return Math.abs(Math.hypot(cell.x,cell.y)-radius*.7)<.35
  return cell.metal
}

function orientation(seed,t,scale) {
  // Orthographic yaw, pitch and a slight tumble. Surfaces rotate through
  // fixed sunlight, while the back and underside fall into cool shadow.
  const a=t+0.68+seed*1.17, b=0.54+0.22*Math.sin(t*2+seed), roll=0.22*Math.sin(t+seed*2.7)
  const C=Math.cos(a), S=Math.sin(a), P=Math.cos(b), Q=Math.sin(b)
  const cr=Math.cos(roll), sr=Math.sin(roll)
  return [[C,S*Q,-S*P],[0,P,Q],[S,-C*Q,C*P]].map(([x,y,z])=>
    [(x*cr-y*sr)*scale,(x*sr+y*cr)*scale,z])
}

// Freeze the first beam direction in the body's frame. Subtract successive
// layers of the cut and reveal fresh faces, even after the miner flies off.
export function excavate(model,seed,stage,cut,pose) {
  if(!stage) return model
  const axes=orientation(seed,pose,1)
  const normal=axes.map(([x,y,z])=>0.72*(x*Math.cos(cut)+y*Math.sin(cut))+0.694*z)
  const cells=new Map()
  for(const [id,cell] of model.cells) {
    const along=cell.x*normal[0]+cell.y*normal[1]+cell.z*normal[2]
    const cross=Math.sqrt(Math.max(0,cell.dist*cell.dist-along*along))
    const edge=Math.abs(cross)/model.radius
    const depth=model.radius-along
    const frontier=stage*0.4+0.15-edge*edge*12+(cell.grit-0.5)*0.9
    if(depth<frontier) continue
    const hot=depth<frontier+1.25
    cells.set(id,{...cell,hot,metal:hot||cell.metal,faces:[]})
  }
  return surface(cells,model.radius)
}

function draw(c,n,model,seed,t,mineral) {
  const vein=veins[mineral]||iron
  c.clearRect(0,0,n,n)
  const scale=n/(2.36*model.radius)
  const axis=orientation(seed,t,scale)
  const [u,v,w]=axis
  const faces=[]
  for(const cell of model.shell) {
    const {x,y,z}=cell
    const cx=u[0]*x+v[0]*y+w[0]*z, cy=u[1]*x+v[1]*y+w[1]*z
    const depth=u[2]*x+v[2]*y+w[2]*z
    for(const side of cell.faces) {
      const j=side.f>>1, sign=side.f%2?-1:1
      const normal=axis[j]
      if(normal[2]*sign<0.015) continue
      const light=sign*((-0.42*normal[0]-0.8*normal[1])/scale+0.38*normal[2])
      const sun=(depth-(cx*0.5+cy*0.82)/scale)/model.radius
      const level=3+light*2.35+sun*1.45+(cell.grit-0.5)*2-side.shade*0.92
      const metal=seam(cell,mineral,model.radius)
      const hot=cell.hot ? 2.7 : 0
      const tone=clamp(Math.round(level+(metal?0.75:0)+hot),0,8)
      faces.push({depth:depth+normal[2]*sign*0.5,metal,tone,
        x:n/2+cx+normal[0]*sign*0.5,y:n/2+cy+normal[1]*sign*0.5,
        h:axis[(j+1)%3],v:axis[(j+2)%3]})
    }
  }
  faces.sort((a,b)=>a.depth-b.depth)
  c.lineJoin='round'
  for(const face of faces) {
    const {x,y,h,v,metal,tone}=face
    const hx=h[0]*0.5,hy=h[1]*0.5,vx=v[0]*0.5,vy=v[1]*0.5
    c.beginPath()
    c.moveTo(x-hx-vx,y-hy-vy)
    c.lineTo(x+hx-vx,y+hy-vy)
    c.lineTo(x+hx+vx,y+hy+vy)
    c.lineTo(x-hx+vx,y-hy+vy)
    c.closePath()
    c.fillStyle=(metal?vein:stone)[tone]
    c.fill()
    c.strokeStyle=metal?vein[0]+'ac':'#090f1ba3'
    c.lineWidth=scale*0.07
    c.stroke()
    // A narrow bevel picks out the sunward lips of individual blocks.
    if(tone>=3 || metal) {
      const sx=hy>0?-1:1, sy=vy>0?-1:1
      c.beginPath()
      c.moveTo(x-hx*sx+vx*sy,y-hy*sx+vy*sy)
      c.lineTo(x+hx*sx+vx*sy,y+hy*sx+vy*sy)
      c.lineTo(x+hx*sx-vx*sy,y+hy*sx-vy*sy)
      c.strokeStyle=metal?vein[8]+'8a':'#d9f3ff47'
      c.lineWidth=scale*0.048
      c.stroke()
    }
  }
}

// At most one small raster per active rock. A steady collision radius
// remains readable through the slow tumble, even in a close pass.
export function voxel(c,id,seed,r,angle,ore=false,damage=0,cut=0,pose=0,mineral) {
  const key=seed%24+(ore?24:0)
  const model=bounded(geology,key,48,()=>boulder(seed%24,ore))
  const n=ore?80:192
  const sprite=bounded(sprites,id,64,()=>{
    const canvas=document.createElement('canvas')
    canvas.width=canvas.height=n
    return {canvas,ctx:canvas.getContext('2d')}
  })
  const frame=Math.floor(angle*(ore?18:110)), stage=Math.floor(damage*12)
  if(sprite.stage!==stage || sprite.key!==key || sprite.cut!==cut || sprite.pose!==pose) {
    sprite.model=excavate(model,seed%24,stage,cut,pose)
    Object.assign(sprite,{stage,key,cut,pose,frame:null})
  }
  if(sprite.frame!==frame || sprite.mineral!==mineral) {
    draw(sprite.ctx,n,sprite.model,seed%24,frame/(ore?18:110),mineral)
    sprite.mineral=mineral
    sprite.frame=frame
  }
  const half=1.18*r
  c.drawImage(sprite.canvas,-half,-half,2*half,2*half)
}
