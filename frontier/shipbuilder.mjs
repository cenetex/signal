import { factoryLine, filterNames } from './factory.mjs';
import { isTool } from './parts.mjs';
import { hexPoint, adjacent } from './hex.mjs';
import { stationPlan } from './station.mjs';
import { blueprint, components, tugComponents, stationComponents, assess } from './modules.mjs';
import { stamp } from './assembly.mjs';

const tones={
  laser:'#ffab56',tractor:'#89ffe5',bridge:'#8cecd0',frame:'#aec3db',hangar:'#f7c98b',
  reactor:'#eb99ec',anchor:'#b6c5d7',hub:'#8cecd0',drill:'#ffc680',slipway:'#85cfff',workshop:'#ff9774',
  drive:'#85cfff','drive+':'#daafff',mining:'#ffc680',cargo:'#b9df94',
  sorter:'#71f2bc',refinery:'#ff9774',battery:'#ff90a1'
};
function icon(kind){
  const c=el('canvas','part');
  c.width=c.height=112;
  c.setAttribute('aria-hidden','true');
  c.getContext('2d').drawImage(stamp(kind),0,0,c.width,c.height);
  return c;
}
const price=cost=>Object.entries(cost).filter(([,n])=>n).map(([k,n])=>n+' '+k).join(' · ');
const el=(tag,cls,text='')=>Object.assign(document.createElement(tag),{className:cls,textContent:text});
const button=(label,onclick)=>Object.assign(el('button','',label),{type:'button',onclick});

// Edits are local snapshots. Only Apply touches the port ledger or the ship.
export function openBuilder(map,realm,order,commit){
  const station=order==='station', tug=order==='tug', building=order && !station && !tug;
  const anchor=station?'hub':'bridge';
  const parts=station?stationComponents:tug?tugComponents.filter(p=>realm.tug.bay||!isTool(p.kind)):components;
  const byKind=new Map(parts.map(c=>[c.kind,c]));
  const subject=station?realm.stars[realm.location]:tug?realm.tug:order||realm.helms.at(-1).ship;
  const start=structuredClone(station?(realm.helms?.at(-1)?.ship.rig?realm.helms.at(-1).ship.layout:stationPlan(subject)):tug?subject.layout:blueprint(subject));
  let layout=start, selected=tug?'frame':station?'drill':'drive', moving=null;
  const history=[];
  const dialog=el('dialog','designer');
  dialog.setAttribute('aria-label',station?'Station designer':'Ship designer');
  const header=el('div','draft-title');
  const cancel=button('Cancel',()=>dialog.close());
  header.append(el('h2','',station?subject.name+' rig':subject.name),cancel);
  const palette=el('div','palette');
  const tools=el('div','tools');
  const board=el('div','blueprint');
  const hint=el('div','detail');
  const drawing=el('div','drawing');
  const undo=button('Undo',()=>{if(history.length){layout=history.pop();moving=null;render();}});
  const clear=button(station?'Hub only':'Bridge only',()=>edit(layout.filter(p=>p.kind===anchor)));
  const remove=button('Remove',()=>edit(layout.filter(p=>p!==moving)));
  if(building) tools.append(clear);
  tools.append(undo,remove);
  drawing.append(tools,board,hint);
  const stats=el('div','readings');
  drawing.append(stats);
  const footer=el('div','estimate');
  const quote=el('div','detail');
  quote.setAttribute('role','status');
  const apply=button(building?'Start build':'Apply changes',()=>{
    dialog.close();
    commit(layout);
  });
  apply.dataset.apply='';
  footer.append(quote,apply);
  dialog.append(el('style','',rules),header,palette,drawing,footer);
  dialog.onclose=()=>dialog.remove();
  dialog.onkeydown=e=>{
    if(e.code==='KeyX') e.stopPropagation();
    if(e.code==='KeyZ' && (e.ctrlKey||e.metaKey)){e.preventDefault();undo.click();}
  };

  function edit(next){
    history.push(layout);
    layout=next;
    moving=null;
    render();
  }
  function at(x,y){return layout.find(p=>p.x===x && p.y===y);}
  function snap(x,y){
    const tile=at(x,y);
    if(tile){
      moving=tile===moving?null:tile;
      render();
      return;
    }
    edit([...layout.filter(p=>p!==moving),{x,y,kind:moving?.kind??selected}]);
  }
  for(const {kind,name,benefit,cost} of parts){
    if(kind===anchor) continue;
    const choice=button(name,()=>{selected=kind;moving=null;render();});
    choice.dataset.fit=kind;
    choice.style.setProperty('--tone',tones[kind]);
    choice.prepend(icon(kind));
    choice.title=benefit+' · '+(price(cost)||'Starter kit');
    palette.append(choice);
  }
  // Seven columns plus the half-cell stagger. Five rows span four full
  // hex heights because adjacent tips overlap by one quarter.
  const width=7.5, height=8/Math.sqrt(3);
  board.style.aspectRatio=String(width/height);
  board.setAttribute('role','group');
  board.setAttribute('aria-label','Assembly grid');
  for(let y=-2;y<=2;y++) for(let x=-3;x<=3;x++){
    const cell=button('',()=>snap(x,y));
    cell.dataset.snap=x+','+y;
    const point=hexPoint(x,y);
    cell.style.left=(point.x+3)*100/width+'%';
    cell.style.top=(point.y+Math.sqrt(3))*100/height+'%';
    cell.style.width=100/width+'%';
    board.append(cell);
  }
  function render(){
    const {capacity,thrust,turn,cost,salvage,limit,reason,drills}=assess(realm,layout,order);
    const part=byKind.get(moving?.kind??selected);
    const gates=layout.some(p=>p.kind==='sorter')?factoryLine(layout).filters??[]:[];
    const gateName=tile=>{
      const index=gates.indexOf(tile);
      return index<0?'Ore sorter':'Filter '+(index+1)+' · '+filterNames[index];
    };
    for(const b of palette.children) b.setAttribute('aria-pressed',!moving&&selected===b.dataset.fit);
    for(const b of board.children){
      const [x,y]=b.dataset.snap.split(',').map(Number);
      const tile=at(x,y);
      const open=!tile && layout.some(p=>p!==moving && adjacent(p,{x,y}));
      b.toggleAttribute('data-open',open);
      b.disabled=tile?tile.kind===anchor:!open;
      if(tile){
        delete b.dataset.ghost;
        if(b.dataset.part!==tile.kind){
          b.dataset.part=tile.kind;
          b.style.setProperty('--tone',tones[tile.kind]);
          b.replaceChildren(icon(tile.kind));
        }
      } else {
        delete b.dataset.part;
        if(open){
          b.style.setProperty('--tone',tones[part.kind]);
          if(b.dataset.ghost!==part.kind){
            b.dataset.ghost=part.kind;
            b.replaceChildren(icon(part.kind),el('span','','+'));
          }
        } else {
          delete b.dataset.ghost;
          b.replaceChildren();
        }
      }
      b.setAttribute('aria-pressed',tile===moving);
      b.title=(tile?.kind==='sorter'?gateName(tile):tile?byKind.get(tile.kind).name:open?'Place '+part.name:'Empty')+' · '+x+', '+y;
      b.setAttribute('aria-label',b.title);
    }
    remove.hidden=!moving;
    clear.disabled=layout.length===1;
    undo.disabled=!history.length;
    hint.replaceChildren(el('b','clear',part.name+' · '),document.createTextNode(moving?
      'Tap + to move':part.benefit+' · '+(price(part.cost)||'Starter kit')));
    if(part.kind==='sorter') hint.textContent=moving?gateName(moving):
      gates.length===3?'All three filters fitted':'Filter '+(gates.length+1)+' · '+filterNames[gates.length]+' · Attach to '+(gates.length?'the last filter':'the crusher');
    const flight=[['Thrust',thrust+'%'],['Turn',turn+'%']];
    const readings=station?[['Drills',drills],...flight]:
      tug?flight:[['Berths',capacity],...flight];
    stats.replaceChildren(...[['Parts',layout.length+' / '+limit],...readings].map(([key,value])=>{
      const row=el('div','',key);
      row.append(el('b','',value));
      return row;
    }));
    quote.replaceChildren();
    const refund=price(salvage||{});
    if(price(cost)) quote.append(el('b','',price(cost)));
    if(reason) quote.append(el('div','caution',reason));
    else if(refund) quote.append(el('div','','Recover '+refund));
    else if(!building && layout!==start && !price(cost)) quote.append(el('b','','Free'));
    apply.disabled=!!reason || (!building && layout===start);
  }
  render();
  map.append(dialog);
  dialog.showModal();
}

const rules=`
#starmap .designer{
  --gap:clamp(12px,1.6vw,24px);
  width:min(96vw,880px);max-width:100vw;max-height:96dvh;overflow:auto;
  padding:var(--gap);gap:var(--gap);align-items:center;
  background:radial-gradient(ellipse at 60% 15%,#142e40,#091725 68%);
  grid-template-columns:minmax(160px,26%) minmax(0,1fr);
  grid-template-areas:'head head' 'palette drawing' 'foot foot';
}
#starmap .designer[open]{display:grid}
#starmap .designer::backdrop{background:#02070cdf}
#starmap .draft-title,#starmap .estimate,#starmap .tools{display:flex;justify-content:space-between;align-items:center;gap:6px}
#starmap .draft-title{grid-area:head;border-bottom:1px solid var(--rule);padding-bottom:12px}
#starmap .draft-title h2{font-size:clamp(16px,2vw,24px)}
#starmap .designer button{font:600 12px var(--mono);letter-spacing:0;padding:5px}
#starmap .draft-title button{padding-inline:12px}
#starmap .drawing{grid-area:drawing;display:grid;gap:10px}
#starmap .tools button{padding:5px 16px}
#starmap .tools button[hidden]{display:none}
#starmap .tools button:last-child:not(:disabled){color:#ffabb4}
#starmap .blueprint{
  width:100%;position:relative;isolation:isolate;container-type:inline-size;
  background:radial-gradient(ellipse,#1a4752,transparent 68%);
}
#starmap .blueprint button{
  position:absolute;min-height:0;height:25%;border:0;border-radius:0;clip-path:var(--hex);
  opacity:1;padding:0;background:linear-gradient(145deg,#335268,#11263b);
}
#starmap .blueprint button:before{
  content:'';position:absolute;inset:1px;clip-path:var(--hex);
  background:linear-gradient(165deg,#102339,#091424);
}
#starmap .blueprint [data-open]{color:var(--tone);font:400 clamp(18px,4cqw,24px) var(--mono);background:color-mix(in srgb,var(--tone) 40%,#132941)}
#starmap .blueprint [data-open]:before{
  background:linear-gradient(155deg,color-mix(in srgb,var(--tone) 17%,#091727),#0a1728);
}
#starmap .blueprint [data-open] span{position:relative;pointer-events:none}
#starmap .part{width:30px;height:30px;pointer-events:none}
#starmap .palette button{justify-content:flex-start;gap:6px}
#starmap .blueprint .part{position:absolute;top:0;left:50%;transform:translateX(-50%);width:auto;height:100%}
#starmap .blueprint [data-part]{background:var(--tone)}
#starmap .blueprint [data-open] .part{opacity:0}
#starmap .blueprint button:is([aria-pressed=true],:focus-visible){background:white;color:var(--ink);outline:none}
#starmap .blueprint button:is([aria-pressed=true],:focus-visible) .part{height:88%;top:6%;filter:brightness(1.35)}
#starmap .blueprint button:is([aria-pressed=true],:focus-visible):before{background:var(--tone)}
@media(hover:hover){
  #starmap .blueprint [data-open]:hover .part{opacity:.82}
  #starmap .blueprint [data-open]:hover span{opacity:0}
  #starmap .blueprint [data-part]:enabled:hover{filter:brightness(1.32)}
}
#starmap .drawing .detail{min-height:1.4em}
#starmap .palette{grid-area:palette;display:grid;gap:6px}
#starmap .palette button{color:var(--tone);background:linear-gradient(105deg,color-mix(in srgb,var(--tone) 13%,#081725),#0a1727)}
#starmap .palette [aria-pressed=true]{background:var(--tone);color:var(--ink)}
#starmap .readings{display:flex;gap:14px;flex-wrap:wrap;font-size:12px;color:#98adbf}
#starmap .readings b{margin-left:5px;color:#f4fbff}
#starmap .palette button{min-height:32px;padding:2px 6px}
#starmap .palette .part{width:26px;height:26px}
#starmap .blueprint button:disabled:not([data-part]){opacity:.24}
#starmap .tools button:disabled{display:none}
#starmap .tools{min-height:34px}
#starmap .estimate{grid-area:foot;border-top:1px solid var(--rule);padding-top:12px}
#starmap .estimate b{color:white}
#starmap .estimate button{background:var(--ice);color:var(--ink);padding:12px;flex-shrink:0}
@media(max-width:780px){
  #starmap .designer{width:min(100vw,500px);max-height:100dvh;gap:8px;grid-template-columns:minmax(0,1fr);grid-template-areas:'head' 'drawing' 'palette' 'foot'}
  #starmap .draft-title{padding-bottom:6px}
  #starmap .readings{font-size:10px;gap:9px}
  #starmap .drawing{gap:6px}
  #starmap .palette{grid-template-columns:repeat(3,1fr);gap:4px}
  #starmap .palette button{font-size:11px;padding:2px;gap:2px;justify-content:center}
  #starmap .palette .part{width:20px;height:20px}
  #starmap .drawing .detail{min-height:3em;font-size:11px}
  #starmap .estimate{padding-top:6px}
}
`;
