import QtQuick 2.12
import QtQuick.Controls 2.15
import QtQuick.Layouts 1.3
import BillfishBookmarks 1.0

Rectangle {
    id: panel
    objectName: "BillfishBookmarksPanel"
    property var fileData
    width: parent ? parent.width : 180
    height: content.implicitHeight + 20
    radius: 6
    color: "#1f1f1f"
    BookmarkBridge { id: bridge; objectName: "BillfishBookmarksBridge"; fileData: panel.fileData }
    ColumnLayout {
        id: content
        anchors { left: parent.left; right: parent.right; top: parent.top; margins: 10 }
        spacing: 7
        RowLayout {
            Layout.fillWidth: true
            Text { text: "精彩时刻"; color: "#eeeeee"; font.bold: true; font.pixelSize: 13; Layout.fillWidth: true }
            Text { text: bridge.marks.length; color: "#929292"; font.pixelSize: 11 }
        }
        Button {
            objectName: "AddBookmarkButton"
            text: "+ 收藏当前时刻"
            enabled: bridge.ready
            Layout.fillWidth: true
            implicitHeight: 29
            onClicked: bridge.add("")
            contentItem: Text { text: parent.text; color: parent.enabled ? "#e7edff" : "#787878"; font.pixelSize: 12; horizontalAlignment: Text.AlignHCenter; verticalAlignment: Text.AlignVCenter }
            background: Rectangle { radius: 4; color: parent.enabled ? (parent.hovered ? "#4965ac" : "#354879") : "#303030" }
            ToolTip.visible: hovered
            ToolTip.text: "Ctrl+B · 保持当前播放状态"
        }
        Text {
            text: bridge.ready ? bridge.positionText + "  ·  Ctrl+B" : "双击视频后可收藏与跳转"
            color: "#999999"
            font.pixelSize: 10
            wrapMode: Text.Wrap
            Layout.fillWidth: true
        }
        Text {
            visible: bridge.error.length > 0
            text: bridge.error
            color: "#e7a58b"
            font.pixelSize: 11
            wrapMode: Text.Wrap
            Layout.fillWidth: true
        }
        Repeater {
            model: bridge.marks
            delegate: Rectangle {
                id: entry
                property string markId: modelData.id
                Layout.fillWidth: true
                implicitHeight: 60
                radius: 4
                color: "#292929"
                RowLayout {
                    id: row
                    anchors { left: parent.left; right: parent.right; top: parent.top; leftMargin: 7; rightMargin: 3 }
                    height: 28
                    spacing: 0
                    Button {
                        objectName: "SeekBookmarkButton"
                        Layout.fillWidth: true
                        implicitHeight: 27
                        enabled: bridge.ready
                        onClicked: bridge.seekMark(entry.markId)
                        contentItem: Text { text: "◆  " + modelData.timeText; color: "#ffce70"; font.pixelSize: 12; verticalAlignment: Text.AlignVCenter }
                        background: Rectangle { color: parent.hovered ? "#353535" : "transparent"; radius: 3 }
                        ToolTip.visible: hovered
                        ToolTip.text: "跳转并保持播放／暂停状态"
                    }
                    Button {
                        objectName: "RemoveBookmarkButton"
                        implicitWidth: 24
                        implicitHeight: 24
                        onClicked: bridge.removeMark(entry.markId)
                        contentItem: Text { text: "×"; color: "#a5a5a5"; font.pixelSize: 17; horizontalAlignment: Text.AlignHCenter; verticalAlignment: Text.AlignVCenter }
                        background: Rectangle { color: parent.hovered ? "#58403b" : "transparent"; radius: 3 }
                        ToolTip.visible: hovered
                        ToolTip.text: "删除此收藏"
                    }
                }
                TextField {
                    objectName: "BookmarkNoteField"
                    anchors { left: parent.left; right: parent.right; top: row.bottom; leftMargin: 7; rightMargin: 6 }
                    height: 28
                    text: modelData.note
                    placeholderText: "添加备注"
                    color: "#d0d0d0"
                    placeholderTextColor: "#747474"
                    font.pixelSize: 11
                    maximumLength: 1000
                    selectByMouse: true
                    leftPadding: 1
                    rightPadding: 1
                    onEditingFinished: {
                        if (text !== modelData.note) bridge.renameMark(entry.markId, text)
                    }
                    background: Rectangle { color: "transparent"; border.width: parent.activeFocus ? 1 : 0; border.color: "#597ac8"; radius: 2 }
                }
            }
        }
        Text {
            visible: bridge.marks.length === 0
            text: "还没有收藏，遇到精彩画面时记下来。"
            color: "#777777"
            font.pixelSize: 11
            wrapMode: Text.Wrap
            Layout.fillWidth: true
        }
    }
}
