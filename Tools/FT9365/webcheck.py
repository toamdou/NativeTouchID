from pathlib import Path as P
from http.server import BaseHTTPRequestHandler,ThreadingHTTPServer
import subprocess as sp,threading,sys
page=b'''<!doctype html><meta charset=utf-8><script>
(async()=>{const report=v=>window.webkit.messageHandlers.result.postMessage(v);
if(!isSecureContext)return report('insecure');
if(!window.PublicKeyCredential?.isUserVerifyingPlatformAuthenticatorAvailable)return report('unsupported');
try {report(await PublicKeyCredential.isUserVerifyingPlatformAuthenticatorAvailable()?'available':'unavailable')}catch{report('error')}
})();</script>'''
class Check(BaseHTTPRequestHandler):
 def log_message(self,*args):pass
 def do_GET(self):
  if self.path!='/' or self.headers.get('Host')!='localhost:'+str(self.server.server_port):self.send_error(404);return
  self.send_response(200);self.send_header('Content-Type','text/html');self.send_header('Cache-Control','no-store');self.send_header('Content-Security-Policy',"default-src 'none'; script-src 'unsafe-inline'; frame-ancestors 'none'");self.end_headers();self.wfile.write(page)
with ThreadingHTTPServer(('127.0.0.1',0),Check) as server:
 threading.Thread(target=server.serve_forever,daemon=True).start()
 try:sys.exit(sp.run([P(__file__).resolve().with_name('WebCheck'),str(server.server_port)],timeout=20).returncode)
 finally:server.shutdown()
