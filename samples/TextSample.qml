import QtQuick

// The samples `text-reference` draws. A file for it needs: a Window that is never shown, with
// the properties `theme` ("dark" or "light") and `textShown` (false: the background alone), and
// opaque Rectangles named "sample" with `label`, `fg` and `color`. Every place and size is on
// whole device pixels, so Direct2D can draw the same glyphs at the same spots; one face's text
// is half a device pixel off the grid both ways, as layout often puts text at 150 %.
Window {
    id: root

    property string theme: "dark"
    property bool textShown: true

    readonly property bool dark: theme === "dark"
    readonly property real dpr: cards.Screen.devicePixelRatio || 1
    readonly property real margin: snap(8)

    // up to whole device pixels
    function snap(v) {
        return Math.ceil(v * dpr) / dpr;
    }

    visible: false
    width: snap(cards.width + 2 * margin)
    height: snap(cards.height + 2 * margin)
    color: dark ? "#16181c" : "#f3f4f6"

    Column {
        id: cards
        x: root.margin
        y: root.margin
        spacing: root.snap(4)

        Repeater {
            model: [
                { name: "body", size: 13, opacity: 1, offGrid: false },
                { name: "small", size: 12, opacity: 1, offGrid: false },
                { name: "large", size: 20, opacity: 1, offGrid: false },
                { name: "faded", size: 13, opacity: 0.5, offGrid: false },
                { name: "offgrid", size: 13, opacity: 1, offGrid: true }
            ]

            Column {
                id: face
                required property var modelData
                spacing: root.snap(4)

                Repeater {
                    model: [
                        { name: "text", fg: root.dark ? "#f2f3f5" : "#1b1d21", bg: root.dark ? "#1e2126" : "#ffffff" },
                        { name: "dim", fg: root.dark ? "#9aa1ac" : "#626a76", bg: root.dark ? "#1e2126" : "#ffffff" },
                        { name: "accent", fg: "#ffffff", bg: "#2f6fdb" }
                    ]

                    Rectangle {
                        id: card
                        required property var modelData
                        objectName: "sample"
                        readonly property string label: face.modelData.name + " " + modelData.name
                        readonly property color fg: modelData.fg
                        width: root.snap(text.implicitWidth + 2 * root.margin)
                        height: root.snap(face.modelData.size * 2)
                        color: modelData.bg

                        Text {
                            id: text
                            readonly property real shift: face.modelData.offGrid ? 0.5 / root.dpr : 0
                            x: root.margin + shift
                            y: root.snap((card.height - implicitHeight) / 2) + shift
                            visible: root.textShown
                            opacity: face.modelData.opacity
                            text: "Résumé (final) — Photos 2024.pdf  WAVE Hamburgefonstiv 0123"
                            color: card.fg
                            font.family: "Segoe UI"
                            font.pixelSize: face.modelData.size
                        }
                    }
                }
            }
        }
    }
}
