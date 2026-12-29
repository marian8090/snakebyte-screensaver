import QtQuick
import Quickshell
import Quickshell.Io
import Quickshell.Wayland
import "Config.js" as Config

// Snake Byte Screen Saver: idle detection, start/stop, screen-off timer, settings and IPC.
// The snakebyte-saver program shows the game and ends by itself on any input but V (video mode)
// and N (next level), which it reports.
//   omarchy-shell snakebyte start | stop | settings | status
Item {
  id: root

  readonly property string home: Quickshell.env("HOME")
  readonly property string program: Qt.resolvedUrl("snakebyte-saver").toString().replace(/^file:\/\//, "")
  readonly property string shellConfigPath: home + "/.config/omarchy/shell.json"
  property var cfg: Config.parse("")
  property var activeCfg: cfg          // what the running screensaver uses (the settings window's Test differs)
  readonly property bool active: saver.running
  property bool screenOff: false
  property bool startedByIdle: false
  property bool testing: false
  property real keyAt: 0               // when V or N was last pressed, in ms
  property string shellJson: ""
  property string clockConfig: ""
  readonly property int stockSeconds: Config.stockSeconds(shellJson)
  readonly property int clockSeconds: Config.clockSeconds(shellJson, clockConfig)

  function start(testCfg, byIdle) {
    if (active) return
    activeCfg = testCfg || cfg
    startedByIdle = !!byIdle
    testing = !!testCfg
    keyAt = 0
    saver.command = Config.command(program, activeCfg)
    saver.running = true
  }

  function stop(reason) {
    if (!active) return
    console.log("snakebyte stop: " + reason)
    saver.running = false
  }

  function heard(line) {
    var view = /^view=([0-3])$/.exec(line)
    if (line === "key") {
      keyAt = Date.now()
      if (screenOff) stop("key while the screen was off")
      else if (offTimer.running) offTimer.restart()
    } else if (view) {                 // V: remember the video mode
      if (testing || screenOff) return   // the key that wakes the screen does nothing else
      var next = {}
      for (var k in cfg) next[k] = cfg[k]
      next.view = Number(view[1])
      save(next)
    } else {
      console.log("snakebyte ended: " + line)
    }
  }

  function save(next) {
    cfg = next
    configFile.setText(Config.serialize(next))
  }

  Process {
    id: saver
    stdout: SplitParser { onRead: line => root.heard(line.trim()) }
    stderr: SplitParser { onRead: line => console.warn(line) }
    onExited: code => {
      if (root.screenOff) Quickshell.execDetached(["omarchy-system-wake"])
      root.screenOff = false
    }
  }

  FileView {
    id: configFile
    path: configDir.ready ? root.home + "/.config/snakebyte-saver/config" : ""
    watchChanges: true
    printErrors: false
    onFileChanged: reload()
    onLoaded: root.cfg = Config.parse(text())
  }
  Process {   // before the config file is opened: a file in a missing directory is never watched
    id: configDir
    property bool ready: false
    command: ["mkdir", "-p", root.home + "/.config/snakebyte-saver"]
    running: true
    onExited: ready = true
  }
  FileView {   // these two are only read, never written
    path: root.shellConfigPath
    watchChanges: true
    printErrors: false
    onFileChanged: reload()
    onLoaded: root.shellJson = text()
  }
  FileView {
    path: root.home + "/.config/apple2-clock/config"
    watchChanges: true
    printErrors: false
    onFileChanged: reload()
    onLoaded: root.clockConfig = text()
  }

  // ----- idle: start unless "stay awake", an app inhibitor, the screensaver toggle, the lock screen
  // or another screensaver says no. A monitor only picks up a new timeout when it is re-created, so
  // switch it off briefly when the setting changes.
  readonly property int startMinutes: cfg.start
  onStartMinutesChanged: rearm.restart()
  Timer { id: rearm; interval: 150 }

  IdleMonitor {
    id: idle
    enabled: root.startMinutes > 0 && !rearm.running
    timeout: Math.max(1, root.startMinutes) * 60
    respectInhibitors: true
    onIsIdleChanged: {
      if (isIdle) root.tryStart()
      else if (root.active && root.startedByIdle && !grace.running) activity.restart()
    }
  }
  Timer {   // input the program never saw, unless it reports V or N just before or after
    id: activity
    interval: 400
    onTriggered: if (Date.now() - root.keyAt > 1500) root.stop("activity")
  }
  function tryStart() {
    if (!active && !gate.running) gate.running = true
  }
  Process {
    id: gate
    command: ["bash", "-c", "omarchy-toggle-enabled screensaver-off && exit 1; "
      + "[[ $(omarchy-shell lock isLocked 2>/dev/null) == true ]] && exit 1; "
      + "hyprctl layers 2>/dev/null | grep -q 'namespace: org.omarchy.screensaver' && exit 1; "
      + "omarchy-shell idle status 2>/dev/null | jq -e '.stayAwake or (.appInhibitors | length > 0)' >/dev/null && exit 1; exit 0"]
    onExited: code => {
      if (code !== 0 || !idle.isIdle) return
      grace.restart()
      root.start(null, true)
    }
  }
  Timer { id: grace; interval: 3000 }
  Timer {   // still idle but refused (e.g. a video was playing): ask again later
    interval: 60000
    repeat: true
    running: idle.isIdle && !root.active
    onTriggered: root.tryStart()
  }

  // ----- while running
  Timer {
    id: offTimer
    interval: Math.max(1, root.activeCfg.off) * 60000
    running: root.active && root.activeCfg.off > 0
    onTriggered: {
      root.screenOff = true
      Quickshell.execDetached(["bash", "-c", "omarchy-brightness-keyboard off; omarchy-brightness-display off"])
    }
  }
  Process {   // never stay behind the lock screen
    id: lockProbe
    command: ["omarchy-shell", "lock", "isLocked"]
    stdout: StdioCollector { onStreamFinished: if (text.trim() === "true") root.stop("locked") }
  }
  Timer {
    interval: 2000
    repeat: true
    running: root.active
    onTriggered: lockProbe.running = true
  }

  LazyLoader {
    id: settings
    Settings {
      service: root
      onDone: settings.active = false
    }
  }

  IpcHandler {
    target: "snakebyte"
    function start(): string { root.start(null, false); return "ok" }
    function stop(): string { root.stop("command"); return "ok" }
    function settings(): string { settings.active = true; return "ok" }
    function status(): string {
      return JSON.stringify({ active: root.active, screenOff: root.screenOff, idle: idle.isIdle, config: root.cfg,
        clash: Config.clash(root.cfg.start, root.stockSeconds, root.clockSeconds) })
    }
  }
}
