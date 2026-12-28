import QtQuick
import QtQuick.Controls.Fusion
import QtQuick.Layouts
import Quickshell
import qs.Commons
import qs.Commons as Commons
import "Config.js" as Config

// The settings window. Changes are kept in "draft" until Save.
FloatingWindow {
  id: window

  property var service
  property var draft: copy(service.cfg)
  readonly property string clash: Config.clash(draft.start, service.stockSeconds, service.clockSeconds)
  signal done()

  title: "Snake Byte Screen Saver"
  color: Commons.Color.popups.background
  implicitWidth: Math.max(480, form.implicitWidth + 24)
  implicitHeight: form.implicitHeight + 24
  minimumSize: Qt.size(implicitWidth, implicitHeight)
  maximumSize: Qt.size(implicitWidth, implicitHeight)
  onVisibleChanged: if (!visible) done()

  function copy(o) { var n = {}; for (var k in o) n[k] = o[k]; return n }
  function change(key, value) {
    var next = copy(draft)
    Config.set(next, key, value)
    draft = next
  }

  component Name: Label { textFormat: Text.PlainText }
  component Spin: SpinBox {
    property string key
    Layout.fillWidth: true
    editable: true
    from: Config.RANGE[key][0]
    to: Config.RANGE[key][1]
    value: window.draft[key]
    onValueModified: window.change(key, value)
  }
  component Flag: CheckBox {
    property string key
    Layout.columnSpan: 2
    checked: window.draft[key] === 1
    onToggled: window.change(key, checked ? 1 : 0)
  }

  Pane {
    anchors.fill: parent
    padding: 0
    background: null
    palette.window: Commons.Color.popups.background
    palette.windowText: Commons.Color.popups.text
    palette.base: Commons.Color.popups.background
    palette.text: Commons.Color.popups.text
    palette.button: Commons.Color.popups.background
    palette.buttonText: Commons.Color.popups.text
    palette.highlight: Commons.Color.accent

    GridLayout {
      id: form
      anchors { fill: parent; margins: 12 }
      columns: 2
      columnSpacing: 14
      rowSpacing: 4

      Name {
        Layout.columnSpan: 2
        Layout.alignment: Qt.AlignHCenter
        Layout.bottomMargin: 8
        text: "Snake Byte Screen Saver"
        font.pixelSize: Style.font.subtitle
        font.bold: true
      }

      Name { text: "Video mode" }
      ComboBox {
        readonly property var views: [0, 2, 1, 3]     // the order of the game's V key
        Layout.fillWidth: true
        model: ["Green", "Green CRT", "Color", "Color CRT"]
        currentIndex: views.indexOf(window.draft.view)
        onActivated: index => window.change("view", views[index])
      }
      Flag { key: "exact"; text: "Pixel-perfect scaling (off: larger, exactly 5:4, smoothed)" }
      Flag { key: "sound"; text: "Sound" }
      Flag { key: "blank"; text: "Black out other monitors" }

      Name { text: "Screensaver after (min, 0 = never)" }
      Spin { key: "start" }
      Name { text: "Then screen off after (min, 0 = never)" }
      Spin { key: "off" }
      Name {
        Layout.columnSpan: 2
        Layout.fillWidth: true
        Layout.preferredWidth: 1
        visible: window.clash !== ""
        wrapMode: Text.WordWrap
        font.bold: true
        text: window.clash
      }

      RowLayout {
        Layout.columnSpan: 2
        Layout.topMargin: 8
        Button { text: "Test"; onClicked: window.service.start(window.copy(window.draft), false) }
        Item { Layout.fillWidth: true }
        Button { text: "Cancel"; onClicked: window.done() }
        Button { text: "Save"; highlighted: true; onClicked: { window.service.save(window.draft); window.done() } }
      }
    }
  }
}
