"""Aggregate only allowlisted events. Never write raw messages, identities, paths or credentials."""
import collections,datetime as dt,re,subprocess as sp,sys

rights={'system.preferences.security':'安全设置','system.install.software':'安装器','system.privilege.admin':'管理员','system.login.screensaver':'锁屏','system.preferences':'系统设置'}
filters={
 'authd':['authenticated']+list(rights),
 'biometrickitd':['matchResult:timestamp:'],
 'coreauthd':['CredentialAdded:'],
 'SecurityAgent':['com.apple.SecurityAgent.ExecuteWithPrivileges','TouchID is not enabled','Screen is being watched','Touch ID provider activated','Touch ID provider activate error','Cannot activate TouchID'],
 'sudo':['evaluatePolicy:1']}

def summarize(lines):
 counts=collections.Counter();last={};right=None;dialogs={}
 for line in lines:
  m=re.match(r'^(\d{4}-\d\d-\d\d \d\d:\d\d:\d\d\.\d+)\s+\S+ (\w+)\[(\d+):\w+\]',line)
  if not m:continue
  t=dt.datetime.fromisoformat(m[1]);proc=m[2];body=line[m.end():]
  def recent(k,limit):return k in last and 0 <= (t-last[k]).total_seconds() <= limit
  if proc=='authd':
   name=next((v for k,v in rights.items() if re.search(r'(?<![\w.])'+re.escape(k)+r'(?![\w.])',body)),None)
   if not name:continue
   if re.search(r'\bauthenticated\b',body):
    if not recent(name,0.2):
     counts[name+' · 系统报告认证完成']+=1
     if recent('credential',1):counts[name+' · 前一秒内有指纹凭据']+=1
     last[name]=t
   else:right=name;last['request']=t
  elif proc=='SecurityAgent' and 'TouchID is not enabled' in body:
   label=(right if recent('request',2) else '未分类')+' · 窗口未启用指纹'
   counts[label]+=1
   dialogs[m[3]]=(t,label)
  elif proc=='SecurityAgent' and 'com.apple.SecurityAgent.ExecuteWithPrivileges' in body:
   prior=dialogs.pop(m[3],None)
   if prior and 0<=(t-prior[0]).total_seconds()<=120:
    counts[prior[1]]-=1
    if not counts[prior[1]]:del counts[prior[1]]
    counts['执行特权命令 · 窗口未启用指纹']+=1
  elif proc=='SecurityAgent':
   for tag,description in [('Screen is being watched','系统报告屏幕受观察'),('Touch ID provider activated','窗口已激活指纹提供程序'),('Touch ID provider activate error','窗口激活指纹提供程序失败'),('Cannot activate TouchID','窗口未创建指纹提供程序')]:
    if tag in body:counts[description]+=1;break
  elif proc=='sudo' and 'evaluatePolicy:1' in body:
   last['sudo']=t
  elif proc=='biometrickitd':
   hit=re.search(r'matchResult:timestamp: ((?:NO-)?MATCH)\b',body)
   if hit:last['sample']=t;last['hit']=hit[1]=='MATCH'
  elif proc=='coreauthd':
   cred=re.search(r'CredentialAdded:\s*([01])\b',body)
   if not cred or not recent('sample',0.15):continue
   del last['sample'];accepted=cred[1]=='1'
   counts[('命中' if last['hit'] else '未命中')+(' · 已添加凭据' if accepted else ' · 未添加凭据')]+=1
   if accepted and last['hit']:
    last['credential']=t
    if recent('sudo',10):counts['sudo 请求后十秒内有指纹凭据']+=1;del last['sudo']
 return counts

def main():
 pred=' OR '.join('(process == "'+proc+'" AND ('+' OR '.join('eventMessage CONTAINS "'+key+'"' for key in keys)+'))' for proc,keys in filters.items())
 with sp.Popen(['/usr/bin/log','show','--last','24h','--style','compact','--info','--predicate',pred],text=True,stdout=sp.PIPE,errors='replace') as p:
  counts=summarize(p.stdout)
  if p.wait():sys.exit('无法获取可用的系统事件')
 print('过去 24 小时可见的事件。相邻事件仅供排查，不能证明是同一请求。')
 for label,n in sorted(counts.items()):print(label,n)
 if not counts:print('无可配对的事件')
if __name__=='__main__':main()
