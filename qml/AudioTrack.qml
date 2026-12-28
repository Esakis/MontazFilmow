import QtQuick
import Montaz

Rectangle {
    required property int track
    required property color borderColor
    property bool dropHighlighted: false
    readonly property bool independentAudio: track === ClipModel.Music || track === ClipModel.Voice
    readonly property color trackColor: track === ClipModel.Music ? "#87bcf4" : "#f1b58b"

    radius: 5
    color: dropHighlighted ? "#232f3b" : "#171b21"
    border.color: dropHighlighted ? trackColor : borderColor
}
