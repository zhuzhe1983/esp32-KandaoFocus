#!/usr/bin/env python3
"""Task-owned browser video fixture: generated pixels, simulated SOAP, real WASM.
Run manually, then test_preview_ui.js through the tracked Playwright wrapper.
"""
import http.server,json,mimetypes,struct,subprocess,tempfile,threading,time
from pathlib import Path
ROOT=Path(__file__).resolve().parents[1]
S='http://www.w3.org/2003/05/soap-envelope';D='http://www.onvif.org/ver10/device/wsdl';M='http://www.onvif.org/ver10/media/wsdl';T='http://www.onvif.org/ver10/schema'
state={'codec':'H264','active':0,'connections':0,'max_active':0,'drop_frames':0,'burst_frames':1};lock=threading.Lock()
class Handler(http.server.BaseHTTPRequestHandler):
    protocol_version='HTTP/1.1'
    def log_message(self,*args):pass
    def reply(self,body,kind='application/json',code=200):
        if not isinstance(body,bytes):body=body.encode()
        self.send_response(code);self.send_header('Content-Type',kind);self.send_header('Content-Length',str(len(body)));self.send_header('Cache-Control','no-store')
        if kind.startswith('text/html'):self.send_header('Content-Security-Policy',"default-src 'self'; script-src 'self' 'unsafe-inline' 'wasm-unsafe-eval'; style-src 'unsafe-inline'; img-src 'self' blob:; media-src 'self' blob:; connect-src 'self'")
        self.end_headers();self.wfile.write(body)
    def do_GET(self):
        path=self.path.split('?')[0]
        if path=='/api/status':return self.reply(json.dumps({'camera':{'connected':True,'streaming':True,'control_ready':True,'tracking':False,'codec':state['codec'],'width':160,'height':96,'fps':10},'network':{'ready':True}}))
        if path=='/api/camera/options':return self.reply(json.dumps({'ok':True,'epoch':1,'video':{'modes':[],'pending':False},'controls':[]}))
        if path=='/api/ota':return self.reply(json.dumps({'ok':True,'version':'0.2.8+stamp_p4_usbc','profile':'stamp_p4_usbc','available':True,'boot_checked':True,'state':'idle','busy':False}))
        if path=='/api/device':return self.reply(json.dumps({'ok':True,'hostname':'fixture','time':{},'ntp':{}}))
        if path=='/api/test/stats':return self.reply(json.dumps(state))
        if path=='/snapshot.jpg':return self.reply(self.server.jpeg,'image/jpeg')
        if path=='/preview.h264':
            with lock:state['active']+=1;state['connections']+=1;state['max_active']=max(state['active'],state['max_active'])
            try:
                self.send_response(200);self.send_header('Content-Type','application/x-focus-h264');self.send_header('X-Focus-Framing','au-v1');self.send_header('Transfer-Encoding','chunked');self.end_headers();sequence=0;capture_start=time.monotonic_ns()//1000;pending=bytearray()
                while state['codec']=='H264':
                    au=self.server.units[sequence%len(self.server.units)];sequence+=1
                    with lock:
                        drop=state['drop_frames']>0
                        if drop:state['drop_frames']-=1
                    if drop:time.sleep(.1);continue
                    packet=struct.pack('>4sIIIQHHHH',b'KF01',len(au),sequence,0,capture_start+(sequence-1)*100000,160,96,10,0)+au
                    for part in [packet[:7],packet[7:33],packet[33:]]:pending.extend(f'{len(part):x}\r\n'.encode()+part+b'\r\n')
                    if sequence%state['burst_frames']==0:self.wfile.write(pending);self.wfile.flush();pending.clear()
                    time.sleep(.1)
                self.wfile.write(b'0\r\n\r\n')
            except (BrokenPipeError,ConnectionResetError):pass
            finally:
                with lock:state['active']-=1
            return
        if path.startswith('/api/'):return self.reply('{"ok":true}')
        relative='index.html' if path=='/' else path.lstrip('/')
        file=ROOT/'web'/relative
        if file.is_file() and file.parent==ROOT/'web':return self.reply(file.read_bytes(),mimetypes.guess_type(file.name)[0] or 'application/octet-stream')
        return self.reply('not found','text/plain',404)
    def do_POST(self):
        data=self.rfile.read(int(self.headers.get('Content-Length','0')))
        if self.path=='/api/test/codec':state['codec']=json.loads(data)['codec'];return self.reply('{"ok":true}')
        if self.path=='/api/test/loss':state['drop_frames']=min(30,max(0,int(json.loads(data)['frames'])));return self.reply('{"ok":true}')
        if self.path=='/api/test/jitter':state['burst_frames']=min(15,max(1,int(json.loads(data)['frames'])));return self.reply('{"ok":true}')
        import re
        op=re.search(r'<s:Body><m:(\w+)>',data.decode());op=op[1] if op else '';ns=M;body=''
        config='<x:Name>USB passthrough</x:Name><x:Encoding>H264</x:Encoding><x:Resolution><x:Width>160</x:Width><x:Height>96</x:Height></x:Resolution>'
        if op=='GetDeviceInformation':ns=D;body='<r:Manufacturer>TEST PATTERN</r:Manufacturer><r:Model>simulated camera</r:Model><r:FirmwareVersion>fixture</r:FirmwareVersion>'
        elif op=='GetServices':ns=D
        elif op=='GetProfiles':body=f'<r:Profiles token="profile0"><x:Name>Synthetic video</x:Name><x:VideoSourceConfiguration><x:SourceToken>video0</x:SourceToken></x:VideoSourceConfiguration><x:VideoEncoderConfiguration token="encoder0">{config}</x:VideoEncoderConfiguration><x:PTZConfiguration/></r:Profiles>'
        elif op=='GetVideoEncoderConfigurations':body=f'<r:Configurations token="encoder0">{config}</r:Configurations>'
        elif op=='GetVideoSources':body='<r:VideoSources token="video0"><x:Framerate>10</x:Framerate></r:VideoSources>'
        elif op=='GetVideoEncoderConfigurationOptions':body='<r:Options><x:JPEG><x:ResolutionsAvailable><x:Width>160</x:Width><x:Height>96</x:Height></x:ResolutionsAvailable><x:FrameRateRange><x:Min>10</x:Min><x:Max>10</x:Max></x:FrameRateRange></x:JPEG></r:Options>'
        else:return self.reply('unsupported','text/plain',500)
        return self.reply(f'<a:Envelope xmlns:a="{S}" xmlns:r="{ns}" xmlns:x="{T}"><a:Body><r:{op}Response>{body}</r:{op}Response></a:Body></a:Envelope>','application/soap+xml')

def main():
    with tempfile.TemporaryDirectory(prefix='focus-preview-ui-') as directory:
        raw=Path(directory)/'fixture.h264';jpeg=Path(directory)/'fixture.jpg'
        subprocess.run(['ffmpeg','-hide_banner','-loglevel','error','-f','lavfi','-i','testsrc2=size=160x96:rate=10','-frames:v','24','-c:v','libx264','-profile:v','baseline','-tune','zerolatency','-x264-params','aud=1:repeat-headers=1:keyint=10:bframes=0','-f','h264',str(raw)],check=True)
        subprocess.run(['ffmpeg','-hide_banner','-loglevel','error','-f','lavfi','-i','testsrc2=size=160x96','-frames:v','1',str(jpeg)],check=True)
        b=raw.read_bytes();starts=[];at=0
        while at+4<len(b):
            size=4 if b[at:at+4]==b'\0\0\0\1' else 3 if b[at:at+3]==b'\0\0\1' else 0
            if size:
                if b[at+size]&31==9:starts.append(at)
                at+=size
            else:at+=1
        starts.append(len(b));units=[b[a:z] for a,z in zip(starts,starts[1:])]
        server=http.server.ThreadingHTTPServer(('127.0.0.1',8797),Handler);server.daemon_threads=True;server.units=units;server.jpeg=jpeg.read_bytes()
        try:print('Synthetic preview fixture on 127.0.0.1:8797',flush=True);server.serve_forever()
        finally:server.server_close()
if __name__=='__main__':main()
