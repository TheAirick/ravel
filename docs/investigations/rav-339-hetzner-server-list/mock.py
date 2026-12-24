"""Loopback-only stand-in for the Hetzner console's API, serving the saved public files. argv: site-dir log-file"""
import sys,json,re,os,threading,hashlib,base64,time,struct
from http.server import ThreadingHTTPServer,BaseHTTPRequestHandler
from urllib.parse import urlparse,parse_qs
HERE=os.path.dirname(os.path.abspath(__file__))
VARIANT=os.environ.get('VARIANT','')
SITE,LOG=sys.argv[1],open(sys.argv[2],'a',buffering=1)
T0=time.time()
def log(*a): LOG.write('%.2f '%(time.time()-T0)+' '.join(map(str,a))+'\n')
PROJ=dict(id=111,name='demo',created='2025-01-01T00:00:00+00:00',role='owner',server_count=1,servers_count=1,volume_count=0,features=[],
 owner=dict(id=5,email='a@example.test',first_name='A',last_name='B',currency='EUR',robot_cn='K0'),usage_alert_threshold=None,favorite=False,is_favorite=False,restricted=False)
USER=dict(id=5,email='a@example.test',first_name='A',last_name='B',robot_cn='K0',locale='en_US',tfa=True,features=[],currency='EUR',vat_rate='0',country='DE',created='2024-01-01T00:00:00+00:00')
LOC=dict(id=1,name='fsn1',description='Falkenstein DC Park 1',country='DE',city='Falkenstein',latitude=50.47,longitude=12.37,network_zone='eu-central')
PRICE=dict(location='fsn1',price_hourly=dict(net='0.0060',gross='0.0071'),price_monthly=dict(net='3.7900',gross='4.5101'),included_traffic=21990232555520,price_per_tb_traffic=dict(net='1.00',gross='1.19'))
STYPE=dict(id=104,name='cx22',description='CX22',cores=2,memory=4.0,disk=40,deprecated=False,deprecation=None,category='cost_optimized',prices=[PRICE],storage_type='local',cpu_type='shared',architecture='x86',locations=[dict(id=1,name='fsn1',deprecation=None,available=True,recommended=True)])
SERVER=dict(id=4711,name='web-1',status='running',created='2025-03-04T05:06:07+00:00',
 public_net=dict(ipv4=dict(id=1,ip='192.0.2.10',blocked=False,dns_ptr='static.10.2.0.192.example.test'),ipv6=dict(id=2,ip='2001:db8::/64',blocked=False,dns_ptr=[]),floating_ips=[],firewalls=[]),
 private_net=[],server_type=STYPE,datacenter=dict(id=4,name='fsn1-dc14',description='Falkenstein 1 virtual DC 14',location=LOC,server_types=dict(supported=[104],available=[104],available_for_migration=[104])),location=LOC,
 image=dict(id=161547269,type='system',status='available',name='ubuntu-24.04',description='Ubuntu 24.04',image_size=None,disk_size=5,created='2024-04-25T13:26:27+00:00',created_from=None,bound_to=None,os_flavor='ubuntu',os_version='24.04',rapid_deploy=True,protection=dict(delete=False),deprecated=None,deleted=None,labels={},architecture='x86'),
 iso=None,rescue_enabled=False,locked=False,backup_window=None,outgoing_traffic=1000,ingoing_traffic=1000,included_traffic=21990232555520,protection=dict(delete=False,rebuild=False),labels={},volumes=[],load_balancers=[],primary_disk_size=40,placement_group=None)
LB=dict(id=77,name='lb-1',created='2025-03-04T05:06:07+00:00',public_net=dict(enabled=True,ipv4=dict(ip='192.0.2.20',dns_ptr='x.example.test'),ipv6=dict(ip='2001:db8::2',dns_ptr='x.example.test')),private_net=[],location=LOC,load_balancer_type=dict(id=1,name='lb11',description='LB11',max_connections=10000,max_services=5,max_targets=25,max_assigned_certificates=10,deprecated=None,prices=[PRICE]),protection=dict(delete=False),labels={},targets=[],services=[],algorithm=dict(type='round_robin'),outgoing_traffic=0,ingoing_traffic=0,included_traffic=1000)
def lst(key,items): return {key:items,'meta':{'pagination':dict(page=1,per_page=50,previous_page=None,next_page=None,last_page=1,total_entries=len(items))}}
def tok(kind): 
    t=dict(id=9001 if kind=='user' else 9002,type=kind,created='2026-12-24T00:00:00+00:00',expires='2027-06-01T00:00:00+00:00',user=USER)
    if kind!='user': t['project']=PROJ
    return t
def u_notes(p): return 'release-notes' in p
def api(m,p,q,body):
    if p=='/_tokens/user': return dict(token=tok('user'),secret_token='x'*64)
    if p=='/_tokens' and m=='POST': return dict(token=tok('project_user'),secret_token='y'*64,role='owner')
    if p=='/_tokens/current': return dict(token=tok('user'))
    if p.startswith('/_tokens'): return lst('tokens',[])
    if p=='/_user': return dict(user=USER)
    if p.startswith('/_preferences'): return {}
    if p=='/_projects': return lst('projects',[PROJ])
    if p.startswith('/_projects/'): return dict(project=PROJ)
    if p=='/servers': return lst('servers',[SERVER])
    if p.endswith('/actions'): return lst('actions',[])
    if re.fullmatch(r'/servers/\d+',p): return dict(server=SERVER)
    if p=='/load_balancers': return lst('load_balancers',[LB])
    if p=='/server_types': return lst('server_types',[STYPE])
    if p=='/locations': return lst('locations',[LOC])
    if u_notes(p): return {'entries':[]}
    if p=='/events': return dict(id='1',type='result',result=dict(channel_id='chan1'),channel_id='chan1')
    key=p.strip('/').split('/')[-1].lstrip('_')
    return lst(key,[])
HOOK=open(HERE+'/hook.js').read()
class H(BaseHTTPRequestHandler):
    protocol_version='HTTP/1.1'
    def log_message(s,*a): pass
    def out(s,code,b,ct,extra={}):
        s.send_response(code); s.send_header('Content-Type',ct); s.send_header('Content-Length',str(len(b)))
        for k,v in extra.items(): s.send_header(k,v)
        s.end_headers(); 
        if s.command!='HEAD': s.wfile.write(b)
    def do(s):
        u=urlparse(s.path); q=parse_qs(u.query); n=int(s.headers.get('Content-Length') or 0); body=s.rfile.read(n).decode('utf8','replace')
        if s.server.server_port==8701: return s.site(u,body)
        cors={'Access-Control-Allow-Origin':'*','Access-Control-Allow-Headers':'Authorization, Content-Type','Access-Control-Allow-Methods':'GET, POST, PUT, PATCH, DELETE, HEAD, OPTIONS','Access-Control-Expose-Headers':'Link, X-Correlation-Id'}
        if s.command=='OPTIONS': return s.out(204,b'','text/plain',cors)
        if s.headers.get('Upgrade','').lower()=='websocket': log('WS',s.path); return s.ws()
        p=u.path[3:] if u.path.startswith('/v1') else u.path
        r=api(s.command,p,q,body); log('API',s.command,s.path,body[:200])
        s.out(200,json.dumps(r).encode(),'application/json',cors)
    do_GET=do_POST=do_PUT=do_PATCH=do_DELETE=do_HEAD=do_OPTIONS=do
    def ws(s):
        k=base64.b64encode(hashlib.sha1((s.headers['Sec-WebSocket-Key']+'258EAFA5-E914-47DA-95CA-C5AB0DC85B11').encode()).digest()).decode()
        s.send_response(101); s.send_header('Upgrade','websocket'); s.send_header('Connection','Upgrade'); s.send_header('Sec-WebSocket-Accept',k); s.end_headers(); s.wfile.flush()
        try:
            while True:
                h=s.rfile.read(2)
                if len(h)<2: break
                n=h[1]&127
                if n==126: n=struct.unpack('>H',s.rfile.read(2))[0]
                mask=s.rfile.read(4); d=bytes(c^mask[i%4] for i,c in enumerate(s.rfile.read(n)))
                if h[0]&15==8: break
                if d==b'ping': s.wfile.write(b'\x81\x04pong'); s.wfile.flush()
        except Exception as e: log('WSERR',e)
        s.close_connection=True
    def site(s,u,body):
        if u.path=='/__log': log('PAGE',body); return s.out(200,b'ok','text/plain')
        f=u.path.strip('/')
        if f=='version': return s.out(200,b'control-panel_26.22.0','text/plain')
        if f.startswith('i18n/'): return s.out(200,open(SITE+'/en.json','rb').read(),'application/json')

        if f=='getter-only-message.html': return s.out(200,open(HERE+'/getter-only-message.html','rb').read(),'text/html')
        if VARIANT=='tolerant' and f=='chunk-CcModRfQ.js':
            t=open(SITE+'/js/'+f).read(); a='t.message.indexOf(`getter`)>=0'; assert t.count(a)==1
            return s.out(200,t.replace(a,a+'||t.message.indexOf(`Cannot set property`)>=0').encode(),'text/javascript')
        if re.fullmatch(r'[\w-]+\.js',f) and os.path.exists(SITE+'/js/'+f): return s.out(200,open(SITE+'/js/'+f,'rb').read(),'text/javascript')
        if f=='styles-6R56FPCG.css': return s.out(200,open(SITE+'/'+f,'rb').read(),'text/css')
        if f=='assets/outdated.js': return s.out(200,open(SITE+'/js/outdated.js','rb').read(),'text/javascript')
        if '.' in f: log('SITE404',s.path); return s.out(404,b'','text/plain')
        h=open(SITE+'/index.html').read()
        a=h.index('return {',h.index('hcAppConfig')); b=h.index('};}</script>',a)
        cfg=json.loads(h[a+7:b+1]); api_='http://localhost:8702'
        cfg.update(login_url=api_+'/oauth/authorize',logout_url=api_+'/logout',api_base_url=api_+'/v1',hetzner_online_api_base_url=api_+'/online/v1',sentry_dsn='',content_api_url=api_+'/content',support_suggestions_api_url=api_+'/sugg',log_level=3)
        h=h[:a+7]+json.dumps(cfg)+h[b+1:]
        h=h.replace('<head>','<head><script>'+HOOK+'</script>',1)
        s.out(200,h.encode(),'text/html; charset=utf-8')
class S(ThreadingHTTPServer): daemon_threads=True; allow_reuse_address=True; request_queue_size=128
a,b=S(('127.0.0.1',8701),H),S(('127.0.0.1',8702),H)
threading.Thread(target=a.serve_forever,daemon=True).start(); log('ready'); b.serve_forever()
