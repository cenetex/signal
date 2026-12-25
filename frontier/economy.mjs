import { advanceYards, receiveFreight } from './yards.mjs'
import { contribute, finishProject } from './descent.mjs'
import { protect, miss, stepRoutes } from './convoys.mjs'
import { deed } from './society.mjs'

// Both live and returning sectors settle the same freight before their
// yard shift. Only the active pilot can collect pay or complete a project.
export function industry(g){
  const traffic=stepRoutes(g)
  const yard=advanceYards(g)
  return traffic || yard
}

export function collect(g,p){
  let credits=0
  for(const line of g.routes||[]){
    if(line.proceeds && (line.from===g.location || line.to===g.location)){
      credits+=line.proceeds
      line.proceeds=0
    }
  }
  p.credits+=credits
  const launched=finishProject(g)
  return [launched,credits?'Freight +'+credits+' CR':''].filter(Boolean).join(' · ')
}

export function resolveWork(g,p,work){
  if(work.missedId) return miss(g,work.missedId)
  let text=work.text
  let {units,credits}=work
  if(work.protectedId){
    const name=protect(g,work.protectedId)
    if(!name) return ''
    units=1
    credits=18
    text=name+' · +18 CR'
    // Award standing with the actual local captain. A peaceful escort
    // shouldn't destroy an unrelated Blackwake ship.
    deed(g,'rescue')
  } else if(units) deed(g,work.ore?'ore':'rescue')
  if(credits) p.credits+=credits
  const build=contribute(g,units)
  if(work.ore && !build) receiveFreight(g,work.ore)
  return build ? (work.protectedId?text+' · ':'')+build : text
}
