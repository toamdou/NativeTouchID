from pathlib import Path as P
import sys
sys.path.insert(0,str(P(__file__).resolve().parent));from auth_events import summarize

def record(time,proc,body):return f'2026-01-01 01:00:{time} Df {proc}[123:abc] {body} PRIVATE_MARKER'
lines=[record('01.000','sudo','evaluatePolicy:1'),record('01.500','biometrickitd','matchResult:timestamp: MATCH'),record('01.503','coreauthd','CredentialAdded:1'),record('01.504','coreauthd','CredentialAdded:1'),record('01.510','authd','authenticated system.preferences.security'),record('03.000','authd','request system.privilege.admin'),record('03.750','SecurityAgent','TouchID is not enabled'),record('04.000','biometrickitd','matchResult:timestamp: NO-MATCH'),record('04.005','coreauthd','CredentialAdded:0'),record('05.000','biometrickitd','matchResult:timestamp: MATCH'),record('06.000','coreauthd','CredentialAdded:0'),record('07.000','authd','authenticated system.preferences.security.other')]
c=summarize(lines);assert 'PRIVATE_MARKER' not in str(c) and len(c)==6 and set(c.values())=={1},c
assert c['命中 · 已添加凭据']==c['未命中 · 未添加凭据']==c['管理员 · 窗口未启用指纹']==1
print('Privacy, duplicate, stale, denial and correlation tests passed')

extra=summarize([record('01.000','SecurityAgent',k) for k in ['Screen is being watched','Touch ID provider activated','Touch ID provider activate error','Cannot activate TouchID']])
assert len(extra)==4 and sum(extra.values())==4 and 'PRIVATE_MARKER' not in str(extra)

failed=record('01.000','SecurityAgent','TouchID is not enabled')
dialog=record('04.000','SecurityAgent','com.apple.SecurityAgent.ExecuteWithPrivileges')
assert summarize([failed,dialog,dialog])=={'执行特权命令 · 窗口未启用指纹':1}
for other in [dialog.replace('[123:', '[999:'),dialog.replace('01:00:', '01:03:'),dialog.replace('04.000','00.000')]:
 assert summarize([failed,other])=={'未分类 · 窗口未启用指纹':1}
