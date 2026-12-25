#!/usr/bin/env python3
"""music_page.py <out.html>: a page to listen to the tracks. It decodes the very files the DSi plays."""
import base64, glob, json, os, sys
root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
ABOUT = [('Paper', 'Plinky kalimba and a soft chip lead, sparse. The closest to PictoChat and the DS menus.'),
         ('Lobby', 'Light bossa nova: electric piano, vibraphone, shaker. Classic elevator music.'),
         ('Waltz', 'Slow jazz waltz with vibraphone and brushes.'),
         ('Night', 'Slow and warm, almost no melody. Stays out of the way the most.'),
         ('Marble', 'Flowing marimba patterns, calm and airy. The busiest of the five.')]
from gen_music import STEP
data = [{'n': n, 'd': d, 'b': base64.b64encode(open(f'{root}/sdcard/_nds/claude/music/{n}.cda', 'rb').read()).decode()} for n, d in ABOUT]
html = '''<!DOCTYPE html><html lang="en"><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1"><title>Claude DS music samples</title>
<style>:root{color-scheme:light dark;--b:#f4f2ee;--c:#fff;--t:#22222a;--d:#676770;--l:#d5d3cd;--a:#b9502c}@media(prefers-color-scheme:dark){:root{--b:#1b1c21;--c:#26272e;--t:#ececf0;--d:#a5a5b0;--l:#3b3c46;--a:#e88a63}}
body{margin:0;background:var(--b);color:var(--t);font:16px/1.5 system-ui,sans-serif}main{max-width:660px;margin:auto;padding:32px 20px}h1{font-size:24px;margin:0 0 6px}p{margin:0;color:var(--d)}
.t{display:grid;grid-template-columns:88px 1fr;gap:4px 16px;align-items:center;background:var(--c);border:1px solid var(--l);border-radius:10px;padding:14px 16px;margin-top:12px}.t.on{border-color:var(--a)}
button{font:inherit;padding:8px 0;border-radius:8px;border:1px solid var(--a);background:none;color:var(--a);cursor:pointer}.on button{background:var(--a);color:var(--c)}
.bar{grid-column:1/-1;height:4px;background:var(--l);border-radius:2px;overflow:hidden}.bar i{display:block;height:100%;width:0;background:var(--a)}label{display:flex;gap:12px;align-items:center;margin:20px 0 4px}input{flex:1;accent-color:var(--a)}</style>
<main><h1>Claude DS background music</h1><p>Five original loops, in the exact files and sound quality the DSi plays. Each one repeats without a gap; "Hear the loop point" jumps to 4 seconds before the end.</p>
<label>Volume <input id="v" type="range" min="0" max="100" value="30"></label><div id="l"></div></main><script>
const v=document.getElementById('v'),l=document.getElementById('l'),D=__DATA__,S=__STEP__,X=[-1,-1,-1,-1,2,4,6,8];let ac,g,cur;
function dec(b){const u=Uint8Array.from(atob(b),c=>c.charCodeAt(0)),v=new DataView(u.buffer),sr=v.getUint32(4,true),n=v.getUint32(8,true);let p=v.getInt16(12,true),i=v.getUint16(14,true),o=new Float32Array((n-4)*2),k=0;
for(let a=16;a<12+n;a++)for(const c of[u[a]&15,u[a]>>4]){const s=S[i];let d=s>>3;if(c&1)d+=s>>2;if(c&2)d+=s>>1;if(c&4)d+=s;p=c&8?Math.max(p-d,-32767):Math.min(p+d,32767);i=Math.max(0,Math.min(88,i+X[c&7]));o[k++]=p/32768}
const f=ac.createBuffer(1,o.length,sr);f.copyToChannel(o,0);return f}
function stop(){if(cur){cur.s.stop();cur.e.classList.remove('on');cur.e.querySelector('button').textContent='Play';cur.e.querySelector('i').style.width=0;cur=null}}
function play(t,e,end){if(!ac){ac=new AudioContext();g=ac.createGain();g.gain.value=v.value/100;g.connect(ac.destination)}ac.resume();stop();t.f=t.f||dec(t.b);const s=ac.createBufferSource();s.buffer=t.f;s.loop=true;s.connect(g);const o=end?t.f.duration-4:0;s.start(0,o);cur={s,e,t,z:ac.currentTime-o};e.classList.add('on');e.querySelector('button').textContent='Stop'}
D.forEach(t=>{const e=document.createElement('div');e.className='t';e.innerHTML='<button>Play</button><div><b>'+t.n+'</b><p>'+t.d+'</p></div><div class="bar"><i></i></div><button style="grid-column:1/-1;border-color:var(--l);background:none;color:var(--d)">Hear the loop point</button>';const[b,c]=e.querySelectorAll('button');b.onclick=()=>cur&&cur.e===e?stop():play(t,e);c.onclick=()=>play(t,e,1);l.append(e)});
v.oninput=()=>g&&(g.gain.value=v.value/100);
(function f(){if(cur){const d=cur.t.f.duration;cur.e.querySelector('i').style.width=((ac.currentTime-cur.z)%d/d*100)+'%'}requestAnimationFrame(f)})();
</script></html>'''.replace('__DATA__', json.dumps(data)).replace('__STEP__', json.dumps(STEP))
open(sys.argv[1], 'w').write(html)
