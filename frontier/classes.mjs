// A class chooses a flight plane, independent of the number of hexes
// bolted together there. Class names stay stable across stars and saves.
const classes=['Tug','Carrier','Warship','Citadel','Ark','Crownship','Bastion',
  'Dreadnought','Monarch','Leviathan','Worldship','Starfort','Sunforge',
  'Dominion','Cathedral','Throne','Firmament']
const stems=['Ember','Ash','Iron','Ivory','Void','Night','Dawn','Cinder','Frost','Storm']
const forms=['Gate','Beacon','Crown','Cradle','Vault','Forge','Temple','Spire','Choir','Seed']
export function rank(n){
  if(classes[n]) return classes[n]
  let index=n-classes.length
  let name=forms[index%forms.length]
  do{
    index=Math.floor(index/stems.length)
    name=stems[index%stems.length]+' '+name
  }while(index>=stems.length)
  return name
}
export const fleetName=n=>rank(n)+'s'
export const domain=n=>['Belt','Reach','Sector','Cluster','Arm','Galaxy','Group','Supercluster','Filament','Void'][n]||rank(n)+' Reach'
export function migrateName(ship){
  if(ship?.name?.includes('Tier ')) ship.name=ship.name.replace(/\bTier (\d+)\b/g,(_,n)=>rank(Number(n)))
}
