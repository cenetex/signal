// A campaign seed controls both the survey chart and the sequence of choices.
// Keep the generator local. Creating a map never consumes the flight world's RNG.
export function rng(seed) {
  let state = seed >>> 0
  return () => {
    state = (state + 0x6d2b79f5) >>> 0
    let n = Math.imul(state ^ state >>> 15, 1 | state)
    n ^= n + Math.imul(n ^ n >>> 7, 61 | n)
    return ((n ^ n >>> 14) >>> 0) / 4294967296
  }
}

function shuffle(random, items) {
  const a = items.slice()
  for (let i = a.length - 1; i > 0; i--) {
    const j = Math.floor(random() * (i + 1))
    const item = a[i]
    a[i] = a[j]
    a[j] = item
  }
  return a
}

const homes = ['Prospect', 'Meridian', 'Orison', 'Vigil']
const names = [
  'Tarn','Quill','Brindle','Bell','Keel','Parallax','Ember','Sable','Nimbus',
  'Echo','Vesper','Sundial','Hush','Drum','Undertow','Caldera','Thistle','Siren',
  'Lumen','Anvil','Veil','Carillon','Cirrus','Sepia','Morrow','Spindle','Umbra',
  'Harrier','Solace','Tempest','Oriel','Rime','Halcyon','Lantern','Rook','Lyric'
]

// Yield order is ore, food, science. Each pair offers a specialist and
// a more self-sufficient alternative for the same primary resource.
const worlds = {
  Forge:  ['#ff8852',3,0,1], Desert: ['#ffd16a',2,1,1],
  Ocean:  ['#63d5ff',0,3,1], Terran: ['#91efb8',1,2,1],
  Ice:    ['#c1e8ff',0,1,3], Gas:    ['#c1a2ff',1,1,2]
}

// Each arm fans out from one home into three choices, two border passes
// and one gate to the core. Disjoint windows keep the lanes planar even
// when two neighbouring arms have very different shapes.
const windows = [
  [74,144,72,115], [235,313,63,109], [165,231,156,192], [66,119,225,254],
  [376,448,70,124], [173,253,256,280], [299,365,160,223], [406,449,243,280]
]
function positions(random) {
  // Start with legal anchors. Move one star at a time, reserving room
  // around the others. A crowded window never forces a full restart.
  const points = [[110,100],[269,88],[195,170],[85,230],[420,104],[208,275],[332,196],[438,269]]
  for (const i of shuffle(random,[...windows.keys()])) {
    const [left,right,top,bottom] = windows[i]
    for (let attempt=0; attempt<12; attempt++) {
      const x = Math.round(left + random()*(right-left))
      const y = Math.round(top + random()*(bottom-top))
      if (points.some(([u,v],j) => i!==j && (u-x)**2 + (v-y)**2 < 100**2)) continue
      points[i] = [x,y]
      break
    }
  }
  return points
}

export function galaxy(seed = 7) {
  const random = rng(seed)
  const chart = []
  const titles = shuffle(random,names)
  const link = (a,b) => {
    chart[a].links.push(b)
    chart[b].links.push(a)
  }
  // Every start gets the same three economic choices, in a different order.
  const pairs = [['Forge','Desert'],['Ocean','Terran'],['Ice','Gas']].map(pair=>shuffle(random,pair))
  const relicDiagonal = Math.floor(random()*2)
  const arms = []
  for (let q=0;q<4;q++) {
    const core = ['Forge','Ocean','Ice'][Math.floor(random()*3)]
    const types = ['Terran', ...shuffle(random,pairs.map(p=>p[0])),
      ...shuffle(random,pairs.map(p=>p[1])), core]
    const ruin = 4 + Math.floor(random()*3)
    const ids = positions(random).map(([u,v],i) => {
      const id = i===0 ? q : 3+7*q+i
      const x = q===1 || q===2 ? 1000-u : u
      const y = q>=2 ? 660-v : v
      const type = types[i]
      const [color,ore,food,science] = worlds[type]
      const bonus = i===7 ? 1 : 0
      chart[id] = { id, name:i===0 ? homes[q] : titles.pop(), x,y,links:[],type,color,
        ore:Math.min(3,ore+bonus)+(i===0 ? 1 : 0), food:Math.min(3,food+bonus),
        science:Math.min(3,science+bonus), relic:i===ruin || (i===7 && q%2===relicDiagonal) }
      chart[id].specialty=industry(chart[id])
      return id
    })
    arms.push(ids)
    for (const [a,b] of [[0,1],[0,2],[0,3],[1,4],[2,6],[3,5],[6,7]]) link(ids[a],ids[b])
    link(ids[2],ids[random()<0.5 ? 1 : 3])
    const [a,b] = [[1,6],[2,5],[4,6],[5,6]][Math.floor(random()*4)]
    link(ids[a],ids[b])
  }
  for (let q=0;q<4;q++) {
    const next = arms[(q+1)%4]
    const pass = q%2===0 ? 4 : 5
    link(arms[q][pass],next[pass])
    link(arms[q][7],next[7])
  }
  return chart
}

// Regional geography changes bearings without invalidating a booked lane.
// Keep 40 units from unrelated lanes. Moves shorter than that cannot drag
// a lane across a junction. Cache just a few projections for chart previews.
const layouts=new Map()
function clear(p,a,b) {
  const x=b.x-a.x, y=b.y-a.y
  const t=Math.max(0,Math.min(1,((p.x-a.x)*x+(p.y-a.y)*y)/(x*x+y*y)))
  return (p.x-a.x-x*t)**2+(p.y-a.y-y*t)**2>=40**2
}
export function regionalLayout(stars,seed){
  let points=layouts.get(seed)
  if(!points){
    const random=rng(seed^0x8b4295e3)
    const horizontal=random()<.5, vertical=random()<.5
    const lines=[]
    for(const a of stars) {
      if(horizontal) a.x=1000-a.x
      if(vertical) a.y=660-a.y
      for(const i of a.links) if(i>a.id) lines.push([a,stars[i]])
    }
    for(let pass=0;pass<2;pass++) for(const a of shuffle(random,stars)){
      for(let attempt=0;attempt<5;attempt++){
        const angle=random()*Math.PI*2, radius=37-attempt*6
        const p={x:Math.round(a.x+radius*Math.cos(angle)),y:Math.round(a.y+radius*Math.sin(angle))}
        if(p.x<70 || p.x>930 || p.y<56 || p.y>598) continue
        if(stars.some(s=>a!==s && (s.x-p.x)**2+(s.y-p.y)**2<100**2)) continue
        if(lines.some(([b,c])=>a!==b && a!==c && !clear(p,b,c))) continue
        if(a.links.some(i=>stars.some(s=>s!==a && s.id!==i && !clear(s,p,stars[i])))) continue
        Object.assign(a,p)
        break
      }
    }
    points=stars.map(({x,y})=>({x,y}))
    if(layouts.size>=8) layouts.delete(layouts.keys().next().value)
    layouts.set(seed,points)
  } else for(const s of stars) Object.assign(s,points[s.id])
}

const habitat={
  Metalworks:['Forge','Desert'],
  Hydroponics:['Ocean','Terran'],
  Observatory:['Ice','Gas'],
  'Core foundry':['Forge','Ice']
}
const colours={
  Forge:['#ff764c','#ed5174','#ffad47'], Desert:['#ffcf87','#fba17f','#f5b946'],
  Ocean:['#56cef5','#23dace','#618bff'], Terran:['#90dcb4','#5af09a','#e0ef91'],
  Ice:['#affaee','#bbe6fc','#d0c4ff'], Gas:['#db8afd','#ffada3','#9877ef']
}
const stems='Ald And Arc Ast Aur Bel Cal Cas Cor Del Eld Ery Ess Gal Hel Ind Kel Kin Lor Lys Mir Nor Orb Pel Per Rig Ser Tal Val Vel Xan Zel'.split(' ')
const endings='ara os in ie us ia en um eth on ax is ana ian ae or eos ice illa idis uma es ena uni ies eo une el ene iro ora iri'.split(' ')

// Odd strides permute all 32 stems. A sector keeps its own cadence while
// each of its systems gets a distinct, short radio name.
export function placeName(seed,index){
  const stem=stems[((seed>>>11)+index*((seed>>>18)|1))&31]
  const suffix=endings[(seed+index*((seed>>>5)|1))&31]
  return stem+suffix
}
function industry(s) {
  if(s.relic) return 'Core foundry'
  if(s.ore>=s.food && s.ore>=s.science) return 'Metalworks'
  return s.food>=s.science?'Hydroponics':'Observatory'
}
export function habitatAt(seed,specialty){
  const choices=habitat[specialty]
  const type=choices[(seed>>>13)&1]
  const [,ore,food,science]=worlds[type]
  return {type,ore,food,science,color:colours[type][(seed>>>8)%3],relic:specialty==='Core foundry',specialty}
}

export function populateRegion(stars,seed,port) {
  regionalLayout(stars,seed)
  const random=rng(seed^0xd40142c5)
  const language=Math.floor(random()*4294967296)
  // Keep an opening at each outer port for nearby food, ore and research.
  // Beyond it, resource clusters give each reach a different advantage.
  for(const s of stars) {
    if(s.id===0) continue
    s.name=placeName(language,s.id)
    if(s.name===port.name) s.name=placeName(language,0)
    const rare=s.relic || (port.relic && s.id>6 && random()<.19)
    const specialty=rare?'Core foundry':s.id>6 && !port.relic && random()<.52?port.specialty:industry(s)
    Object.assign(s,habitatAt(Math.floor(random()*4294967296),specialty))
  }
}
