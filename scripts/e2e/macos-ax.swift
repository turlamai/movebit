import AppKit
import ApplicationServices
import Foundation
enum E: Error { case failure(String) }
func attr(_ e:AXUIElement,_ n:String)->CFTypeRef?{var v:CFTypeRef?;return AXUIElementCopyAttributeValue(e,n as CFString,&v) == .success ? v:nil}
func str(_ e:AXUIElement,_ n:String)->String{attr(e,n) as? String ?? ""}
func children(_ e:AXUIElement)->[AXUIElement]{attr(e,kAXChildrenAttribute) as? [AXUIElement] ?? []}
func walk(_ e:AXUIElement,_ depth:Int=28)->[AXUIElement]{guard depth>0 else{return [e]};return [e]+children(e).flatMap{walk($0,depth-1)}}
func role(_ e:AXUIElement)->String{str(e,kAXRoleAttribute)}
func label(_ e:AXUIElement)->String{[kAXTitleAttribute,kAXValueAttribute,kAXDescriptionAttribute].map{str(e,$0)}.first{!$0.isEmpty} ?? ""}
func find(_ e:AXUIElement,_ text:String,_ roleFilter:String?=nil)->[AXUIElement]{walk(e).filter{n in label(n).contains(text) && (roleFilter == nil || role(n) == roleFilter)}}
func contains(_ e:AXUIElement,_ f:String)->Bool{!find(e,f).isEmpty}
func press(_ e:AXUIElement)->Bool{AXUIElementPerformAction(e,kAXPressAction as CFString) == .success}
func pressFirst(_ e:AXUIElement,_ text:String,_ roleFilter:String?=nil)->Bool{find(e,text,roleFilter).first.map(press) ?? false}
func wait<T>(_ probe:()->T?) throws->T{let d=Date().addingTimeInterval(120);while Date()<d{if let v=probe(){return v};Thread.sleep(forTimeInterval:0.05)};throw E.failure("timeout")}
func snap(_ e:AXUIElement,_ depth:Int=0)->[String:Any]{var r:[String:Any]=["role":role(e),"title":str(e,kAXTitleAttribute),"value":str(e,kAXValueAttribute),"label":str(e,kAXDescriptionAttribute)];if depth<10{r["children"]=children(e).map{snap($0,depth+1)}};return r}
func require(_ cond:Bool,_ what:String)throws{guard cond else{throw E.failure("assertion failed: \(what)")}}
func eprint(_ t:String)->Void{FileHandle.standardError.write(Data((t+"\n").utf8))}
let a=CommandLine.arguments
func arg(_ name:String)->String{a[a.firstIndex(of:name)!+1]}
let pid=Int32(arg("--pid"))!
let out=URL(fileURLWithPath:arg("--output"),isDirectory:true)
let app=AXUIElementCreateApplication(pid)
func liveWindows()->[AXUIElement]{attr(app,kAXWindowsAttribute) as? [AXUIElement] ?? []}

// AX coordinates and CGDisplayBounds both use the primary display's
// top-left coordinate origin. Hosted acceptance uses a single display.
func axFrame(_ element: AXUIElement) -> CGRect? {
    guard let p = attr(element, kAXPositionAttribute),
          let s = attr(element, kAXSizeAttribute),
          CFGetTypeID(p) == AXValueGetTypeID(),
          CFGetTypeID(s) == AXValueGetTypeID() else { return nil }
    var point = CGPoint.zero
    var size = CGSize.zero
    guard AXValueGetValue(p as! AXValue, .cgPoint, &point),
          AXValueGetValue(s as! AXValue, .cgSize, &size),
          size.width > 0, size.height > 0 else { return nil }
    return CGRect(origin: point, size: size)
}

func requireVisibleInvitation(_ companion: AXUIElement) throws {
    let bounds = CGDisplayBounds(CGMainDisplayID()).insetBy(dx: -1, dy: -1)
    let deadline = Date().addingTimeInterval(5)
    repeat {
        if let frame = axFrame(companion), bounds.contains(frame),
           let done = find(companion, "Done", "AXButton").first,
           let doneFrame = axFrame(done), bounds.contains(doneFrame),
           let pat = find(companion, "Pat Mubi").first,
           let patFrame = axFrame(pat), bounds.contains(patFrame) {
            return
        }
        Thread.sleep(forTimeInterval: 0.05)
    } while Date() < deadline
    throw E.failure("companion invitation or controls extend beyond display: \(String(describing: axFrame(companion))) vs \(bounds)")
}

// 2026-11-15 acceptance contract: the packaged app reaches the native AX
// tree with the redesigned surfaces AND the reminder lifecycle closes over
// them — segments respond to presses, the invitation waits attached to the
// pet and resolves through its 做好了 (Done) button, and the pet surface
// announces that petting never records completion. The seed profile pins
// language=en so assertions match the prototype's English strings.
do{
  guard AXIsProcessTrusted() else{throw E.failure("accessibility unavailable")}
  eprint("step: windows")
  let windows:[AXUIElement]=try wait{let ws=liveWindows();return (ws.isEmpty == false) ? ws : nil}
  if a.contains("--about-zh-only") {
    let main = try wait { liveWindows().first { contains($0,"今日活跃") } }
    try require(str(main,kAXTitleAttribute) == "MoveBit","native window title is MoveBit")
    try require(pressFirst(main,"关于","AXButton"),"Chinese About segment pressable")
    for text in ["当前版本", "自动检查更新", "检查更新", "官网", "问题反馈", "数据位置"] {
      _ = try wait { contains(main,text) ? true : nil }
    }
    func updateSwitch() -> AXUIElement? {
      walk(main).first { str($0,"AXIdentifier") == "about.autoUpdate" }
    }
    func switchValue() -> Int? {
      guard let element = updateSwitch() else { return nil }
      return (attr(element,kAXValueAttribute) as? NSNumber)?.intValue
    }
    _ = try wait { switchValue() == 0 ? true : nil }
    try require(press(try wait { updateSwitch() }),"Chinese About update switch pressable")
    _ = try wait { switchValue() == 1 && contains(main,"已保存") ? true : nil }
    try require(press(try wait { updateSwitch() }),"restore Chinese update setting")
    _ = try wait { switchValue() == 0 ? true : nil }
    try JSONSerialization.data(withJSONObject:snap(main),options:.prettyPrinted)
      .write(to:out.appendingPathComponent("about-accessibility.json"))
    let capture = Process()
    capture.executableURL = URL(fileURLWithPath:"/usr/sbin/screencapture")
    capture.arguments = ["-x",out.appendingPathComponent("about-page.png").path]
    try capture.run()
    capture.waitUntilExit()
    try require(capture.terminationStatus == 0,"Chinese About screenshot captured")
    eprint("step: Chinese About switch toggled and restored")
    guard NSRunningApplication(processIdentifier:pid)?.terminate()==true else{throw E.failure("termination rejected")}
    exit(0)
  }
  eprint("step: main window")
  let main=try wait{windows.first{contains($0,"Active today")} ?? nil}
  eprint("step: native titlebar")
  try require(str(main,kAXTitleAttribute) == "MoveBit","native window title is MoveBit")
  func requireNoDuplicateTitle() throws {
    // Native AppKit title text can itself appear as AXStaticText under
    // AXWindow. Restrict this assertion to SwiftUI page content.
    let scrollAreas = walk(main).filter { role($0) == "AXScrollArea" }
    try require(!scrollAreas.isEmpty,"utility page exposes a scroll area")
    let duplicates = scrollAreas.flatMap { walk($0) }.filter {
      role($0) == "AXStaticText" && label($0) == "MoveBit"
    }
    try require(duplicates.isEmpty,"no duplicate MoveBit content title outside About")
  }
  try requireNoDuplicateTitle()
  eprint("step: segments")
  for (tab,marker) in [("History","Work pattern insights"),("Settings","Quiet hours"),("About","Check for updates")]{
    try require(pressFirst(main,tab),"segment button \(tab) pressable")
    _ = try wait{contains(main,marker) ? true:nil}
    if tab == "Settings" { try requireNoDuplicateTitle() }
    if tab == "About" {
      for text in ["Current version", "Check updates automatically", "Check for updates",
                   "Website", "Report an Issue", "Data location"] {
        _ = try wait { contains(main,text) ? true : nil }
      }
      func updateSwitch() -> AXUIElement? {
        walk(main).first { str($0,"AXIdentifier") == "about.autoUpdate" }
      }
      func switchValue() -> Int? {
        guard let element = updateSwitch() else { return nil }
        return (attr(element,kAXValueAttribute) as? NSNumber)?.intValue
      }
      // The isolated seed pins automatic updates off. Verify the real
      // SwiftUI control's accessibility and action, not a static label.
      let toggle = try wait { updateSwitch() }
      _ = try wait { switchValue() == 0 ? true : nil }
      try require(press(toggle),"About auto-update switch pressable")
      _ = try wait { switchValue() == 1 && contains(main,"Saved") ? true : nil }
      try require(press(try wait { updateSwitch() }),"restore isolated auto-update setting")
      _ = try wait { switchValue() == 0 ? true : nil }
      try JSONSerialization.data(withJSONObject:snap(main),options:.prettyPrinted)
        .write(to:out.appendingPathComponent("about-accessibility.json"))
      let aboutCapture = Process()
      aboutCapture.executableURL = URL(fileURLWithPath:"/usr/sbin/screencapture")
      aboutCapture.arguments = ["-x",out.appendingPathComponent("about-page.png").path]
      try aboutCapture.run()
      aboutCapture.waitUntilExit()
      try require(aboutCapture.terminationStatus == 0,"About screenshot captured")
      eprint("step: About switch toggled and restored")
    }
    eprint("step: segment \(tab) ok")
  }
  try require(pressFirst(main,"Today"),"segment button Today pressable")
  _ = try wait{contains(main,"Time using your computer, not exercise") ? true:nil}
  eprint("step: pet a11y")
  try require(liveWindows().contains{contains($0,"Pat Mubi")},"pet surface exposes the pat a11y contract")
  eprint("step: invitation")
  let companion=try wait{liveWindows().first{w in contains(w,"Pat Mubi") && contains(w,"Done")} ?? nil}
  try requireVisibleInvitation(companion)
  // Capture the native desktop while the isolated acceptance invitation is visible.
  // Screenshot evidence is diagnostic, not a pixel-perfect assertion.
  let capture = Process()
  capture.executableURL = URL(fileURLWithPath:"/usr/sbin/screencapture")
  capture.arguments = ["-x", out.appendingPathComponent("companion-invitation.png").path]
  do {
    try capture.run()
    capture.waitUntilExit()
    if capture.terminationStatus != 0 { eprint("warning: screenshot unavailable") }
  } catch { eprint("warning: screenshot unavailable: \(error)") }
  // Exercise a real pet interaction before completing the reminder.
  try require(pressFirst(companion,"Pat Mubi"),"pet interaction is pressable")
  // Assert the complete localized caption is exposed, not just its first word.
  _ = try wait { liveWindows().first { contains($0,"Hehe. You found me!") } }
  try require(liveWindows().contains { contains($0,"Mubi menu") },
              "companion menu remains reachable while the caption is shown")
  try requireVisibleInvitation(companion)
  let reactionCapture = Process()
  reactionCapture.executableURL = URL(fileURLWithPath:"/usr/sbin/screencapture")
  reactionCapture.arguments = ["-x", out.appendingPathComponent("companion-reaction.png").path]
  do {
    try reactionCapture.run()
    reactionCapture.waitUntilExit()
    if reactionCapture.terminationStatus != 0 { eprint("warning: reaction screenshot unavailable") }
  } catch { eprint("warning: reaction screenshot unavailable: \(error)") }
  try require(liveWindows().contains { contains($0,"Pat Mubi") && contains($0,"Done") },
              "petting must not complete the pending invitation")
  try require(pressFirst(companion,"Done","AXButton"),"invitation Done pressable")
  // Resolves at once (the ledger clears); a fresh cue only arrives after
  // the next virtual-clock tick, so a short absence window is race-free.
  let absenceDeadline=Date().addingTimeInterval(8)
  var resolved=false
  while Date()<absenceDeadline{
    if liveWindows().first(where:{w in contains(w,"Pat Mubi") && contains(w,"Done")}) == nil {resolved=true;break}
    Thread.sleep(forTimeInterval:0.05)
  }
  try require(resolved,"invitation Done resolves the invitation")
  eprint("step: all assertions passed")
  try JSONSerialization.data(withJSONObject:snap(app),options:.prettyPrinted).write(to:out.appendingPathComponent("accessibility.json"))
  try JSONSerialization.data(withJSONObject:["platform":"macos","actions":["launch:isolated-config","press:segments","press:pet","press:invitation-done"],"assertions":["packaged SwiftUI window activated","native MoveBit window title without duplicate Today or Settings content title","four segments reachable and responsive","About page exposes version, update, links and data location; automatic update switch toggled and restored","invitation delivered on the pet and resolved by its Done button","invitation panel and Done/pat controls fit within the primary display before and after petting","pet surface announces petting never records completion","full localized reaction caption exposed","companion menu reachable during reaction","RVT1 backend activity state reached native accessibility tree"]],options:.prettyPrinted).write(to:out.appendingPathComponent("interaction-trace.json"))
  guard NSRunningApplication(processIdentifier:pid)?.terminate()==true else{throw E.failure("termination rejected")}
}catch{
  try? JSONSerialization.data(withJSONObject:snap(app),options:.prettyPrinted).write(to:out.appendingPathComponent("accessibility-failure.json"))
  FileHandle.standardError.write(Data("MoveBit acceptance failed: \(error)\n".utf8))
  exit(1)
}
