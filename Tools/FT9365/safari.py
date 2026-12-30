"""Local Safari capability check. No navigation to external sites, credentials or account requests."""
from http.server import BaseHTTPRequestHandler,ThreadingHTTPServer
import secrets,subprocess as sp,threading,sys
page='''<!doctype html><html lang="zh-CN"><meta charset=utf-8><title>星耀 · 通行密钥检查</title>
<style>body{font:16px system-ui;color-scheme:light dark;max-width:34em;margin:18vh auto;padding:2em}h1{font-size:24px}p{line-height:1.7;opacity:.75}strong{color:#008e86}</style>
<h1>Safari 通行密钥检查</h1><strong id="result">正在查询平台认证器…</strong><p>本次仅查询浏览器能力，不会创建或读取任何通行密钥。检查完成后可关闭此页。</p>
<script>
(async()=>{
 const options={available:'平台认证器可用',unavailable:'浏览器报告平台认证器不可用',insecure:'当前页面不属于安全上下文',unsupported:'浏览器未提供查询接口',error:'查询未完成'};
 let v='error';try{
 if(!isSecureContext)v='insecure';
 else if(!window.PublicKeyCredential?.isUserVerifyingPlatformAuthenticatorAvailable)v='unsupported';
 else v=await PublicKeyCredential.isUserVerifyingPlatformAuthenticatorAvailable()?'available':'unavailable';
 }catch{}
 document.querySelector('#result').textContent=options[v];
 await fetch(location.pathname,{method:'POST',body:v,credentials:'omit',cache:'no-store'});
})();</script></html>'''.encode()
path='/'+secrets.token_hex(16);event=threading.Event();answers=[]
class Handler(BaseHTTPRequestHandler):
 def log_message(self,*args):pass
 def setup(self):super().setup();self.connection.settimeout(3)
 def valid(self):return self.path==path and self.headers.get('Host')==host
 def do_GET(self):
  if not self.valid():self.send_error(404);return
  self.send_response(200);self.send_header('Content-Type','text/html; charset=utf-8');self.send_header('Cache-Control','no-store');self.send_header('Content-Security-Policy',"default-src 'none'; style-src 'unsafe-inline'; script-src 'unsafe-inline'; connect-src 'self'; frame-ancestors 'none'");self.end_headers();self.wfile.write(page)
 def do_POST(self):
  if not self.valid() or self.headers.get('Origin')!='http://'+host or self.headers.get('Content-Length') not in {str(x) for x in range(1,15)}:self.send_error(400);return
  v=self.rfile.read(int(self.headers['Content-Length']))
  if v not in (b'available',b'unavailable',b'insecure',b'unsupported',b'error'):self.send_error(400);return
  self.send_response(204);self.end_headers();answers.append(v.decode());event.set()
with ThreadingHTTPServer(('127.0.0.1',0),Handler) as server:
 host='localhost:'+str(server.server_port);threading.Thread(target=server.serve_forever,daemon=True).start()
 try:
  sp.run(['/usr/bin/open','-g','-b','com.apple.Safari','http://'+host+path],check=True,timeout=8)
  if not event.wait(22):sys.exit('Safari: inconclusive')
  print('Safari platform authenticator:',answers[0])
 finally:server.shutdown()
