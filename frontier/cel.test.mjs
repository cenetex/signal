import test from 'node:test';
import assert from 'node:assert/strict';
import { model, project } from './cel.mjs';
import { globe } from './orbit.mjs';
import { ring, outpost } from './harbours.mjs';
import { tug, cargo } from './hulls.mjs';

test('joined cells omit interior faces, including after a cut',()=>{
  assert.equal(model(v=>v.box(-1,0,0,1,0,0,'steel')).length,14);
  assert.equal(model(v=>{
    v.box(-1,0,0,1,0,0,'steel');
    v.set(0,0,0,null);
  }).length,12);
});

test('flight models keep their silhouette inside the atlas through full turns',()=>{
  function fits(build,radius,turns=1) {
    const faces=model(build);
    assert.ok(faces.length);
    let extent=0;
    function corner(x,y) {
      extent=Math.max(Math.abs(x),Math.abs(y),extent);
    }
    const c={save(){},restore(){},scale(){},beginPath(){},moveTo:corner,
      lineTo:corner,closePath(){},stroke(){},fill(){}};
    for(let i=0;i<turns;i++) project(c,faces,Math.PI*2*i/turns,1);
    assert.ok(extent>0 && extent<radius,'extent '+extent+' in '+radius);
  }
  for(const key of ['pilot','finch','gull','crew']) fits(v=>tug(v,key),10,48);
  for(const key of ['frame','coil','mail','buoy'])
    fits(v=>cargo(v,key),key==='buoy'?3.5:key==='frame'?10:9,key==='mail'?1:24);
  for(const haven of [true,false]){
    for(let level=0;level<=3;level++) fits(v=>outpost(v,level,haven),18);
    for(const online of [true,false]){
      const build=v=>ring(v,haven,online);
      fits(build,19,24);
      assert.ok(model(build).every(f=>Math.hypot(f.x,f.y)>7));
    }
  }
});

test('orbital worlds have stepped lighting on a closed shell',()=>{
  for(const moon of [true,false]) {
    const faces=model(v=>globe(v,moon));
    assert.ok(new Set(faces.map(f=>f.ramp[3])).size>=6);
    for(let i=0;i<6;i+=2)
      assert.equal(faces.filter(f=>f.f===i).length,faces.filter(f=>f.f===i+1).length);
  }
});
