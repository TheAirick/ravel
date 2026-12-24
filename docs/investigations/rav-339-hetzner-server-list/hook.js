(()=>{const q=[];const send=(...a)=>{q.push(a.join(' ').slice(0,1500))};const X=window.XMLHttpRequest;
Error.prototype.toJSON=function(){return this.name+": "+this.message+" @ "+String(this.stack).slice(0,1100)};
const fmt=v=>{try{if(v instanceof Error)return v.name+': '+v.message+' @ '+(v.stack||'').slice(0,900);if(typeof v==='object')return JSON.stringify(v).slice(0,300);return String(v)}catch(e){return '?'+e}};
const flush=()=>{if(!q.length)return;const x=new X;x.open('POST','/__log');x.send(q.splice(0).join('\n   | '))};
for(const k of ['log','info','warn','error','debug']){const o=console[k].bind(console);console[k]=(...a)=>{if(k==='error'||k==='warn'||window.__all)send('console.'+k,...a.map(fmt));o(...a)}}
addEventListener('error',e=>send('window.error',fmt(e.error||e.message),e.filename,e.lineno,e.colno));
addEventListener('unhandledrejection',e=>send('unhandledrejection',fmt(e.reason)));
const T=(id,type,x)=>Object.assign({id,type,token:type+'-made-up',created:'2026-12-24T00:00:00+00:00',expires:'2027-06-01T00:00:00+00:00',user:{id:5,email:'a@example.test',first_name:'A',last_name:'B',robot_cn:'K0'}},x);
if(!/tokens=/.test(document.cookie))document.cookie='tokens='+encodeURIComponent(JSON.stringify({9001:T(9001,'user')}))+';Path=/';
send('start',navigator.userAgent,location.href);
let n=0;const st=()=>{const b=document.body;send('STATE#'+(++n),location.pathname,'loadingRows='+document.querySelectorAll('hc-data-view-item-loading').length,'serverRows='+document.querySelectorAll('hc-server-list-item-row').length,'notif='+[...document.querySelectorAll('hc-page-notifications,hc-page-notification')].map(e=>e.textContent.trim()).join('/').slice(0,200),'text='+(b?b.innerText:'').replace(/\s+/g,' ').slice(0,350))};
setInterval(flush,400);[3,8,14,20].forEach(t=>setTimeout(st,t*1000));})();
