// Reproducible Windows icon from canonical Mubi tokens; no blue tile.
import fs from 'node:fs';
function generate(t){
 const sizes=[256,128,64,48,32,24,16], frames=[];
 const rgb=h=>[1,3,5].map(i=>parseInt(h.slice(i,i+2),16));
 const mix=(a,b,v)=>a.map((x,i)=>Math.round(x+(b[i]-x)*v));
 function poly(path){const nums=path.match(/-?\d+(?:\.\d+)?/g).map(Number);let p=[[nums[0],nums[1]]];for(let i=2;i<nums.length;i+=6){let [x,y]=p[p.length-1];for(let j=1;j<=24;j++){let u=j/24,v=1-u;p.push([v*v*v*x+3*v*v*u*nums[i]+3*v*u*u*nums[i+2]+u*u*u*nums[i+4],v*v*v*y+3*v*v*u*nums[i+1]+3*v*u*u*nums[i+3]+u*u*u*nums[i+5]])}}return p}
 const shapes=["finLeft","finRight","body"].map(k=>poly(t.geometry[k]));
 function inside(p,x,y){let b=false;for(let i=0,j=p.length-1;i<p.length;j=i++){const [xi,yi]=p[i],[xj,yj]=p[j];if((yi>y)!=(yj>y)&&x<(xj-xi)*(y-yi)/(yj-yi)+xi)b=!b}return b}
 const bodyLight=rgb(t.colors["mubi.body.light"]),bodyDeep=rgb(t.colors["mubi.body.deep"]),fin=rgb(t.colors["mubi.fin"]),ink=rgb(t.colors["mubi.ink"]);
 const ell=(x,y,cx,cy,rx,ry)=>((x-cx)/rx)**2+((y-cy)/ry)**2<=1;
 function sample(x,y){const ax=Math.max(Math.abs(x-512)-274,0),ay=Math.max(Math.abs(y-512)-274,0);if(ax*ax+ay*ay>180**2)return null;
 let c=mix([253,250,243],[225,214,197],y/1024);
 let px=(x-236)/4.6,py=(y-175)/4.6;
 if(ell(px,py,60,131,26,4))c=mix(c,[173,153,127],.35);
 if(inside(shapes[0],px,py)||inside(shapes[1],px,py))c=fin;
 if(inside(shapes[2],px,py))c=mix(bodyLight,bodyDeep,Math.max(0,Math.min(1,(py-16)/108)));
 const e=t.geometry.eye;if(ell(px,py,e.leftCx,e.cy,e.rx,e.ry)||ell(px,py,e.rightCx,e.cy,e.rx,e.ry))c=ink;
 if(ell(px,py,37,77,5,2.3)||ell(px,py,83,77,5,2.3))c=mix(c,[215,142,120],.45);
 if(Math.abs(px-60)<=5 && Math.abs(py-(76+2*(1-((px-60)/5)**2)))<=.85)c=ink;
 return c;}
 for(const n of sizes){const stride=Math.ceil(n/32)*4, buf=new Uint8Array(40+n*n*4+stride*n),v=new DataView(buf.buffer);v.setUint32(0,40,true);v.setInt32(4,n,true);v.setInt32(8,n*2,true);v.setUint16(12,1,true);v.setUint16(14,32,true);v.setUint32(20,n*n*4,true);
 for(let y=0;y<n;y++)for(let x=0;x<n;x++){let sums=[0,0,0],count=0;for(let j=0;j<3;j++)for(let i=0;i<3;i++){const c=sample((x+(i+.5)/3)*1024/n,(y+(j+.5)/3)*1024/n);if(c){count++;for(let k=0;k<3;k++)sums[k]+=c[k]}}const pos=40+((n-1-y)*n+x)*4;if(count){for(let k=0;k<3;k++)buf[pos+k]=Math.round(sums[2-k]/count);buf[pos+3]=Math.round(count*255/9)}else buf[40+n*n*4+(n-1-y)*stride+(x>>3)]|=128>>(x%8);}
 frames.push(buf);}
 let offset=6+16*sizes.length;const out=new Uint8Array(offset+frames.reduce((a,b)=>a+b.length,0)),d=new DataView(out.buffer);d.setUint16(2,1,true);d.setUint16(4,sizes.length,true);for(let i=0;i<sizes.length;i++){const p=6+i*16;out[p]=out[p+1]=sizes[i]%256;d.setUint16(p+4,1,true);d.setUint16(p+6,32,true);d.setUint32(p+8,frames[i].length,true);d.setUint32(p+12,offset,true);out.set(frames[i],offset);offset+=frames[i].length;}return out;
}
const tokens=JSON.parse(fs.readFileSync(new URL('../assets/mubi/tokens.json',import.meta.url),'utf8'));
fs.writeFileSync(new URL('../assets/icon.ico',import.meta.url),generate(tokens));
