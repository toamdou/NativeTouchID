import Foundation
import Security
import LocalAuthentication
import CoreGraphics

// Never open a keychain or ask the sensor for a match outside LocalAuthentication.
let rules: [(String,String,SecAccessControlCreateFlags)] = [
    ("current","当前指纹集",.biometryCurrentSet), ("any","任意已登记指纹",.biometryAny),
    ("presence","用户在场（允许系统密码）",.userPresence), ("password","设备密码",.devicePasscode)]
let mode = CommandLine.arguments.dropFirst().first ?? "check"
guard CommandLine.arguments.count<=2 && (mode=="check" || mode=="owner" || rules.contains(where:{$0.0==mode})) else {exit(64)}
func local() -> Bool {
    guard getuid() != 0, let session=CGSessionCopyCurrentDictionary() as? [String:Any],
          session[kCGSessionOnConsoleKey as String] as? Bool == true, session[kCGSessionUserIDKey as String] as? Int == Int(getuid()),
          session[kCGSessionLoginDoneKey as String] as? Bool == true, session["CGSSessionScreenIsLocked"] as? Bool != true else{return false}
    return ["SSH_TTY","SSH_CLIENT","SSH_CONNECTION"].allSatisfy{ProcessInfo.processInfo.environment[$0]==nil}
}
guard local(), mode=="check" || (isatty(0)==1 && isatty(1)==1) else {print("仅在已解锁的本机会话中可用");exit(64)}
var index=0
var active:LAContext?
func next(){
    let names=[("owner","机主认证")]+rules.map{($0.0,$0.1)}
    if index>=names.count {exit(0)}
    let (id,title)=names[index];index+=1
    if mode != "check" && mode != id {next();return}
    guard local() else {exit(64)}
    let context=LAContext(); active=context; context.interactionNotAllowed = mode=="check"
    context.touchIDAuthenticationAllowableReuseDuration=0
    let reason="星耀本机验证 · "+title+"。仅使用内存规则，不访问账户或钥匙串。"
    let reply:(Bool,Error?)->Void = { ok,error in
        DispatchQueue.main.async {
            guard active === context else {return}
            context.invalidate();active=nil
            let code=(error as NSError?)?.code ?? 0
            if ok {print(title,"系统已通过本次请求，具体认证方式由系统决定")}
            else if let e=error as? LAError,e.code == .notInteractive {print(title,"需要本机交互，尚未验证")}
            else {print(title,"未通过",code)}
            if mode != "check" {exit(ok ? 0:1)}
            next()
        }
    }
    if id=="owner" {context.evaluatePolicy(.deviceOwnerAuthentication,localizedReason:reason,reply:reply)}
    else {
        var error:Unmanaged<CFError>?
        guard let pair=rules.first(where:{$0.0==id}),let rule=SecAccessControlCreateWithFlags(nil,kSecAttrAccessibleWhenUnlockedThisDeviceOnly,pair.2,&error) else {
            if let e=error {_=e.takeRetainedValue()};print(title,"规则创建失败");context.invalidate();active=nil
            if mode != "check" {exit(2)};next();return
        }
        context.evaluateAccessControl(rule,operation:.useItem,localizedReason:reason,reply:reply)
    }
}
DispatchQueue.main.asyncAfter(deadline:.now()+(mode=="check" ? 15:60)){active?.invalidate();print("请求已超时");exit(2)}
DispatchQueue.main.async {next()};dispatchMain()
