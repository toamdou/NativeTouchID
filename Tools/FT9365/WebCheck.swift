import AppKit
import WebKit
// Capability query only. No credential creation, assertion, device enumeration or browser profile.
final class Probe: NSObject, WKNavigationDelegate, WKScriptMessageHandler {
    let origin: URL
    init(_ url:URL) { origin=url }
    func webView(_ webView: WKWebView, decidePolicyFor action: WKNavigationAction, decisionHandler: @escaping (WKNavigationActionPolicy) -> Void) {
        decisionHandler(action.request.url == origin ? .allow : .cancel)
    }
    func userContentController(_ userContentController:WKUserContentController,didReceive message:WKScriptMessage) {
        guard message.frameInfo.isMainFrame, message.frameInfo.request.url == origin,
              let value=message.body as? String, ["available","unavailable","insecure","unsupported","error"].contains(value) else {exit(2)}
        print("WebKit platform authenticator:", value);exit(value=="available" ? 0 : 1)
    }
}
let app=NSApplication.shared
app.setActivationPolicy(.prohibited)
guard CommandLine.arguments.count==2, let port=UInt16(CommandLine.arguments[1]),port>=1024 else {exit(64)}
let url=URL(string:"http://localhost:\(port)/")!
let probe=Probe(url)
let config=WKWebViewConfiguration();config.websiteDataStore = .nonPersistent()
config.userContentController.add(probe,name:"result")
let view=WKWebView(frame:.zero,configuration:config);view.navigationDelegate=probe
view.load(URLRequest(url:url))
DispatchQueue.main.asyncAfter(deadline:.now()+15) {print("WebKit: inconclusive");exit(2)}
app.run()
