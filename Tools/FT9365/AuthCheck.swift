import Foundation
import LocalAuthentication
import Security
import CoreGraphics

// Never access the user's keychain. This object exists in memory for this invocation only.
func temporaryRule() -> SecAccessControl? {
    var error: Unmanaged<CFError>?
    let rule = SecAccessControlCreateWithFlags(nil, kSecAttrAccessibleWhenUnlockedThisDeviceOnly, .biometryCurrentSet, &error)
    if let error = error { _ = error.takeRetainedValue() }
    return rule
}
func reason(_ error: Error?) -> String {
    guard let err = error as? LAError else { return "系统返回错误 \((error as NSError?)?.code ?? 0)" }
    switch err.code {
    case .biometryLockout: return "指纹已锁定，请按系统提示使用密码"
    case .biometryNotAvailable: return "当前会话无法使用指纹"
    case .biometryNotEnrolled: return "系统未发现已登记的指纹"
    case .userCancel, .systemCancel, .appCancel: return "验证已取消"
    case .userFallback: return "已选择密码，本次指纹验证结束"
    case .notInteractive: return "需要本机交互"
    case .authenticationFailed: return "验证未通过"
    default: return "认证错误 \(err.errorCode)"
    }
}
func interactiveSession() -> Bool {
    guard isatty(STDIN_FILENO) == 1, isatty(STDOUT_FILENO) == 1, getuid() != 0,
          ProcessInfo.processInfo.environment["SSH_CONNECTION"] == nil,
          let session = CGSessionCopyCurrentDictionary() as? [String:Any],
          session[kCGSessionOnConsoleKey as String] as? Bool == true,
          session[kCGSessionUserIDKey as String] as? Int == Int(getuid()),
          session[kCGSessionLoginDoneKey as String] as? Bool == true, session["CGSSessionScreenIsLocked"] as? Bool != true else { return false }
    return true
}
let mode = CommandLine.arguments.dropFirst()
if mode.isEmpty {
    for (label,policy) in [("应用指纹",LAPolicy.deviceOwnerAuthenticationWithBiometrics),("机主认证",.deviceOwnerAuthentication)] {
        let context = LAContext(); var error:NSError?
        let ok = context.canEvaluatePolicy(policy,error:&error)
        print(label, ok ? "策略可用" : reason(error), context.biometryType == .touchID ? "Touch ID" : "")
        context.invalidate()
    }
    print("内存访问控制规则",temporaryRule() == nil ? "创建失败" : "已创建，尚未验证")
    exit(0)
}
guard mode.count == 1, let name = mode.first, ["app","access"].contains(name), interactiveSession() else { print("请从本机已解锁的终端运行");exit(64) }
let context = LAContext()
context.touchIDAuthenticationAllowableReuseDuration = 0
var err:NSError?
guard context.canEvaluatePolicy(.deviceOwnerAuthenticationWithBiometrics,error:&err),context.biometryType == .touchID else { print(reason(err));exit(1) }
func finish(_ success:Bool, _ error: Error?) {
    DispatchQueue.main.async {
        context.invalidate()
        print(success ? "本次系统指纹验证通过" : reason(error));exit(success ? 0 : 1)
    }
}
let prompt = "星耀指纹自检，仅验证本次请求，不更改设置"
if name == "access" {
    guard let rule = temporaryRule() else {exit(2)}
    context.evaluateAccessControl(rule, operation:.useItem, localizedReason:prompt,reply:finish)
} else {
    context.evaluatePolicy(.deviceOwnerAuthenticationWithBiometrics,localizedReason:prompt,reply:finish)
}
DispatchQueue.main.asyncAfter(deadline:.now()+60) { context.invalidate();print("本次自检已到时");exit(2) }
dispatchMain()
