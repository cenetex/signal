// The world simulation and the pilot's little belts remain ordinary JSON.
// Only the nested flight fields have large, repeatable scenery. Compare to
// a fresh field once per layout and store sparse changes in array order.
import { makeField } from './range.mjs'

const baselines=new WeakMap()
// enter() retires the archived region object before mutating its fields.
// Every departure creates a new one, so archive identity is a generation key.
const packedArchives=new WeakMap()
const collections=['rocks','ports','traffic']

function pack(field){
  if(!field?.ship || !Number.isInteger(field.seed)) return field
  let base=baselines.get(field)
  if(!base || base.seed!==field.seed || base.level!==field.level){
    base=makeField(field.seed,field.ship)
    baselines.set(field,base)
  }
  // Older full saves can have a different flight geometry. Carry it
  // verbatim rather than moving a parked ship into a newly placed rock.
  if(field.layout!==base.layout) return field
  const packed={...field,changes:{}}
  for(const key of collections){
    const current=field[key], original=base[key]
    // Removed raiders or haulers can change the order of a whole cohort.
    if(current?.length!==original.length) continue
    const changes={}
    for(let i=0;i<current.length;i++){
      const row=current[i], ref=original[i]
      for(const k in row){
        if(row[k]!==ref[k]) (changes[i]??={})[k]=row[k]
      }
      for(const k in ref){
        if(!(k in row)){ changes[i]=null; break }
      }
    }
    if(Object.values(changes).includes(null)) continue
    packed.changes[key]=changes
    delete packed[key]
  }
  return packed
}

function unpack(field){
  if(!field?.changes) return field
  const base=makeField(field.seed,field.ship)
  for(const key of collections){
    const changes=field.changes[key]
    if(!changes) continue
    field[key]=base[key].map((item,i)=>({...item,...changes[i]}))
  }
  if(field.anchorRock) field.anchorRock=field.rocks.find(r=>r.id===field.anchorRock.id)??null
  delete field.changes
  baselines.set(field,base)
  return field
}

function regionFields(region,convert){
  const stars=region.stars.map(star=>{
    if(!star.hangars) return star
    const hangars={}
    for(const [level,field] of Object.entries(star.hangars)) hangars[level]=convert(field)
    return {...star,hangars}
  })
  return {...region,stars}
}

function transform(g,convert){
  const view=regionFields(g,convert)
  if(g.helms) view.helms=g.helms.map(convert)
  view.archive={}
  for(const [address,region] of Object.entries(g.archive||{})){
    if(convert===pack){
      let cached=packedArchives.get(region)
      if(!cached){
        cached=regionFields(region,pack)
        packedArchives.set(region,cached)
      }
      view.archive[address]=cached
    } else view.archive[address]=regionFields(region,unpack)
  }
  return view
}

export function encodeRealm(g){
  return JSON.stringify(transform(g,pack))
}

export function decodeRealm(json){
  const g=JSON.parse(json)
  if(!g?.stars) return null
  g.routes??=[]
  return transform(g,unpack)
}
