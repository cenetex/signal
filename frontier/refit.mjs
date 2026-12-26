import { factoryLine, filterNames } from './factory.mjs'
// The hull stays in its flight frame. The camera changes scale, never the
// coordinates stored on the ship. A socket is an immediate one-part order.
import { assembly, stamp, pitch, vesselWidth } from './assembly.mjs'
import { partsGuide, assess, commitLayout, components, stationComponents, tugComponents } from './modules.mjs'
import { adjacent } from './hex.mjs'
import { isTool, missingTools, starterTools } from './parts.mjs'
import { sockets } from './sockets.mjs'

export function fittingSite(g){
  const ship=g.helms?.at(-1)?.ship
  if(!ship) return {target:'tug',layout:g.tug.layout,parts:tugComponents}
  return {target:ship.rig?'station':null,layout:ship.layout,parts:ship.rig?stationComponents:components}
}

// Recheck the current hull on click. A stale joint cannot spend stock twice.
export function attach(g,site,kind,x,y){
  const current=fittingSite(g)
  if(current.layout!==site.layout || current.target!==site.target) return 'Hull changed'
  const layout=[...site.layout,{kind,x,y}]
  const result=commitLayout(g,layout,site.target,true)
  return fittingSite(g).layout===site.layout?result:''
}

function icon(kind){
  const tile=document.createElement('canvas')
  tile.width=tile.height=96
  tile.getContext('2d').drawImage(stamp(kind),0,0,96,96)
  return tile
}

export function openRefit(g,ship,save,exit){
  const root=document.getElementById('refit')
  const joints=document.getElementById('joints')
  const strip=document.getElementById('parts')
  const detail=document.getElementById('partDetail')
  const status=document.getElementById('fitStatus')
  const finish=document.getElementById('finishFit')
  const title=document.getElementById('bayTitle')
  const undo=document.getElementById('undoFit')
  const launch=document.getElementById('launchTug')
  const track=document.getElementById('trackPart')
  const {layout,target,parts}=fittingSite(g)
  const tug=target==='tug'
  const bay=tug && g.tug.bay
  const kit=!!bay && (!bay.launched || missingTools(layout).length>0)
  title.hidden=!kit
  finish.hidden=kit
  undo.onclick=()=>{
    const last=g.tug.layout.at(-1)
    if(!isTool(last.kind) || bay.launched) return
    // Only unlaunched, outermost snaps can go back in the supply bin.
    const line=bay.lines.find(l=>l.kind===last.kind)
    if(line.stock) return
    line.stock++
    g.tug.layout=g.tug.layout.slice(0,-1)
    save('tug')
    select(choices.find(p=>p.kind===last.kind))
  }
  let selected,zoom,offset
  document.body.classList.add('fitting')
  root.hidden=false
  root.classList.toggle('kit',kit)
  finish.textContent='Done'
  launch.onclick=finish.onclick=exit
  track.onclick=()=>{
    if(g.tug.tracking===selected.kind) delete g.tug.tracking
    else g.tug.tracking=selected.kind
    save()
    exit()
  }
  root.onclick=e=>{if(!kit && e.target===root) exit()}
  const choices=kit?starterTools:parts.slice(1).filter(p=>!isTool(p.kind))
  for(const part of choices){
    const b=document.createElement('button')
    b.title=part.name+' · '+part.benefit
    b.setAttribute('aria-label',part.name)
    b.append(icon(part.kind))
    if(kit){
      const label=document.createElement('span')
      label.textContent=part.name
      b.append(label,document.createElement('b'))
    }
    b.onclick=()=>select(part)
    strip.append(b)
  }

  function select(part){
    selected=part
    render()
  }

  function render(success=''){
    const site=fittingSite(g), {layout,target}=site
    const {kind,name,cost,benefit}=selected
    const sorting=kind==='sorter'
    const line=sorting && factoryLine(layout)
    const gates=line?.filters?.length||0
    const next=filterNames[gates]
    const remaining=kit?missingTools(layout):[]
    const ready=kit && !remaining.length
    launch.hidden=!ready
    undo.hidden=!kit || bay.launched || !isTool(layout.at(-1).kind)
    if(kit) title.querySelector('span').textContent=ready?'Launch when you like the layout.':'Choose a part, then tap a + on your control pod.'
    for(const [i,b] of Array.from(strip.children).entries()){
      b.setAttribute('aria-pressed',!ready && choices[i]===selected)
      if(kit){
        const {stock}=bay.lines.find(l=>l.kind===choices[i].kind)
        b.disabled=!stock
        b.lastChild.textContent=stock?'×'+stock:'✓'
      }
    }
    // Both tools fit the control itself. A rebuilt, crowded pod can
    // still accept them on the outer rim when the centre is full.
    let open=ready?[]:sockets(layout,ship.angle)
    if(sorting){
      const tail=line.filters?.at(-1)??line.intake?.[0]
      open=next && tail?open.filter(p=>adjacent(p,tail)):[]
    }
    if(kit){
      const inner=open.filter(p=>adjacent(p,{x:0,y:0}))
      if(inner.length) open=inner
    }
    const plan=assembly(layout,target==='tug'?'#ffb45f':ship.color)
    const cell=target==='tug'?pitch*29*ship.r/13/Math.max(plan.w,plan.h):
      pitch*vesselWidth(ship)/Math.max(plan.w,plan.h/.72)
    // Include the hull itself in the fit even when an entire rim is full.
    const ca=Math.abs(Math.cos(ship.angle)),sa=Math.abs(Math.sin(ship.angle))
    const halfX=Math.max((plan.w*ca+plan.h*sa)/(2*pitch),...open.map(p=>Math.abs(p.dx)+.58))
    const halfY=Math.max((plan.h*ca+plan.w*sa)/(2*pitch),...open.map(p=>Math.abs(p.dy)+.58))
    const yard=g.stars[g.location].yard
    const frames=yard?.frame||0
    const guide=tug?partsGuide(g,kind):null
    const tracking=tug && g.tug.tracking===kind
    track.hidden=!tracking && !(guide?.mineral && g.rigFlown && g.stars[g.location].pop &&
      !(kind==='mining' && layout.some(p=>p.kind===kind)))
    if(!track.hidden) track.textContent=tracking?'Stop tracking':'Find '+guide.mineral
    const price=guide?.cost.coil?'1 frame + 1 coil · Returns 1 plate':kind==='frame' && (frames || target==='tug')?frames+' ready':
      Object.entries(cost).map(([k,n])=>n+' '+k).join(' · ')
    detail.textContent=kit?'Crafted parts':!sorting?name+' · '+price:
      next?'Filter '+(gates+1)+' · '+next+' · '+price:'All three filters fitted'
    const top=(kit?title:finish).getBoundingClientRect().bottom+12
    const bottom=detail.parentElement.getBoundingClientRect().top-12
    const spacing=Math.min(kit?124:88,(innerWidth-28)/(2*halfX),Math.max(100,bottom-top)/(2*halfY))
    zoom=spacing/cell
    offset=innerHeight/2-(top+bottom)/2
    joints.style.top=(innerHeight/2-offset)+'px'
    joints.style.setProperty('--size',spacing+'px')
    joints.style.setProperty('--angle',ship.angle+'rad')
    joints.replaceChildren()
    let firstError='',allowed=false
    for(const {x,y,dx,dy} of open){
      const {reason}=assess(g,[...layout,{kind,x,y}],target,true)
      const b=document.createElement('button')
      b.dataset.joint=x+','+y
      b.style.left=dx*spacing+'px'
      b.style.top=dy*spacing+'px'
      b.setAttribute('aria-label','Attach '+name+' at '+x+', '+y)
      b.disabled=!!reason
      firstError ||= reason
      if(!reason) allowed=true
      const plus=document.createElement('span')
      plus.textContent='+'
      b.append(plus,icon(kind))
      b.onclick=()=>{
        const error=attach(g,site,kind,x,y)
        if(error){status.textContent=error;return}
        save(target)
        if(kit){
          const next=missingTools(g.tug.layout)[0]
          select(next||selected)
          if(!next) launch.focus({preventScroll:true})
          else strip.children[choices.indexOf(next)].focus({preventScroll:true})
        }else render(sorting?next+' filter fitted'+(gates===2?' · Only slag discarded':''):name+' attached')
      }
      joints.append(b)
    }
    const reason=firstError==='Press a frame first'?
      (yard?.ferrite || yard?.plate>=2 || ['ferrite','plate'].includes(g.stars[g.location].flow?.input)?
        'Close Build to let the press finish':'Tow ferrite to a refinery'):firstError
    status.textContent=ready?'Mining laser + tractor fitted':
      success || (sorting && !open.length?(line.reason || (next?'Clear a joint beside the last filter':'Iron → silica → copper')):
        !open.length?'Hull full':!allowed?reason:
        kit?name+' · '+benefit:'Tap + to attach · '+benefit)
    status.classList.toggle('missing',!ready && !success && !allowed)
  }
  // Start with a part the pilot can actually use. The rest remain
  // selectable so tapping a missing part explains its recipe.
  const first=sockets(layout)[0]
  const rack=tug && !g.tug.refitted && g.stars[g.location].yard?.frame && choices.find(p=>p.kind==='cargo')
  const tracked=tug && choices.find(p=>p.kind===g.tug.tracking)
  const filter=target==='station' && factoryLine(layout).filters?.length<3 && choices.find(p=>p.kind==='sorter')
  const ready=kit?missingTools(layout)[0]:tracked || rack || filter || first && choices.find(part=>!assess(g,[...layout,
    {kind:part.kind,x:first.x,y:first.y}],target,true).reason)
  select(ready||choices[0])
  const focus=kit && !launch.hidden?launch:strip.children[choices.indexOf(selected)]
  focus?.focus({preventScroll:true})
  return {
    kit,
    frame(view){
      view.zoom=zoom
      view.x=ship.x
      view.y=ship.y+offset/zoom
      view.refit=true
      view.building=kit
    },
    resize(){render()},
    close(){
      root.hidden=true
      root.onclick=finish.onclick=launch.onclick=track.onclick=undo.onclick=null
      undo.hidden=title.hidden=true
      root.classList.remove('launching')
      launch.hidden=true
      finish.hidden=strip.hidden=false
      joints.replaceChildren()
      strip.replaceChildren()
      document.body.classList.remove('fitting')
    }
  }
}
