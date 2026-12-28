.pragma library
// The settings file (~/.config/snakebyte-saver/config, key=value) and the other screensavers' timers.

var CLOCK = "io.github.marian8090.apple2-clock"
var DEFAULTS = { view: 0, exact: 1, sound: 0, start: 10, off: 0, blank: 1, monitor: "" }
var RANGE = { view: [0, 3], exact: [0, 1], sound: [0, 1], start: [0, 1440], off: [0, 1440], blank: [0, 1] }

function set(cfg, key, value) {
  if (!DEFAULTS.hasOwnProperty(key)) return
  var r = RANGE[key]
  if (!r) { cfg[key] = String(value).slice(0, 63); return }
  var n = Number(value)
  if (String(value).trim() === "" || !isFinite(n)) return
  cfg[key] = Math.min(r[1], Math.max(r[0], Math.round(n)))
}

function parse(text) {
  var cfg = {}, k
  for (k in DEFAULTS) cfg[k] = DEFAULTS[k]
  String(text || "").split("\n").forEach(function(line) {
    line = line.split("#")[0]
    var i = line.indexOf("=")
    if (i > 0) set(cfg, line.slice(0, i).trim(), line.slice(i + 1).trim())
  })
  return cfg
}

function serialize(cfg) {
  var out = "# Snake Byte Screen Saver. Written by the settings window.\n"
  for (var k in DEFAULTS) out += k + "=" + cfg[k] + "\n"
  return out
}

function command(program, cfg) {
  return [program, "--view", String(cfg.view), "--exact", String(cfg.exact), "--sound", String(cfg.sound),
          "--blank", String(cfg.blank), "--monitor", cfg.monitor]
}

// Seconds until Omarchy's own screensaver starts (0 = off), read from shell.json the way Omarchy reads it.
function stockSeconds(shellJson) {
  var n = NaN
  try { n = Number(JSON.parse(shellJson).idle.screensaver) } catch (e) {}
  return isFinite(n) && n >= 0 ? Math.floor(n) : 150
}

// The same for the Apple ][ clock, 0 if it is not installed on the bar.
function clockSeconds(shellJson, clockConfig) {
  if (String(shellJson).indexOf('"' + CLOCK + '"') < 0) return 0
  var m = /^\s*start\s*=\s*(\d+)/m.exec(clockConfig)
  return (m ? Number(m[1]) : 10) * 60
}

function duration(seconds) {
  return seconds < 60 ? seconds + " s" : Math.round(seconds / 6) / 10 + " min"
}

// What to tell the user when another screensaver has a timer too; "" when there is nothing to say.
function clash(startMinutes, stock, clock) {
  if (!(startMinutes > 0)) return ""
  var own = startMinutes * 60, name, other
  if (clock > 0 && (!(stock > 0) || clock <= stock)) { name = "The Apple ][ clock"; other = clock }
  else if (stock > 0) { name = "Omarchy's own screensaver"; other = stock }
  else return ""
  return name + " starts after " + duration(other) + (other <= own
    ? ", so Snake Byte (" + duration(own) + ") will not start by itself."
    : ", on top of Snake Byte (" + duration(own) + ").")
}
