import QtQuick
import TypeFast

Window {
    id: root

    required property string streamHost
    required property int streamPort
    required property string streamPin

    width: 1280
    height: 720
    visible: true
    color: "black"
    title: "TypeFast - " + streamHost

    onActiveChanged: if (!active) video.releaseAllKeys()

    function videoContentRect() {
        if (video.videoWidth <= 0 || video.videoHeight <= 0)
            return Qt.rect(0, 0, width, height);
        const aspect = video.videoWidth / video.videoHeight;
        let w = width;
        let h = height;
        if (width / height > aspect)
            w = height * aspect;
        else
            h = width / aspect;
        return Qt.rect((width - w) / 2, (height - h) / 2, w, h);
    }

    function videoNormX(px) {
        const r = videoContentRect();
        return (px - r.x) / r.width;
    }

    function videoNormY(py) {
        const r = videoContentRect();
        return (py - r.y) / r.height;
    }

    VideoItem {
        id: video
        anchors.fill: parent
        host: root.streamHost
        port: root.streamPort
        pin: root.streamPin
        focus: true

        // System keys (Alt+Tab, the Windows key, Ctrl+Alt+Del) never reach us.
        Keys.onPressed: function(ev) {
            if (!ev.isAutoRepeat)
                video.sendKey(ev.nativeScanCode, true);
            ev.accepted = true;
        }
        Keys.onReleased: function(ev) {
            if (!ev.isAutoRepeat)
                video.sendKey(ev.nativeScanCode, false);
            ev.accepted = true;
        }
    }

    MouseArea {
        anchors.fill: parent
        hoverEnabled: true
        cursorShape: video.cursorVisible ? Qt.BlankCursor : Qt.ArrowCursor
        acceptedButtons: Qt.LeftButton | Qt.RightButton | Qt.MiddleButton | Qt.BackButton | Qt.ForwardButton

        function tfButton(b) {
            if (b === Qt.LeftButton) return 0;
            if (b === Qt.RightButton) return 1;
            if (b === Qt.MiddleButton) return 2;
            if (b === Qt.BackButton) return 3;
            return 4;
        }

        onPositionChanged: function(m) { video.sendMouseMove(root.videoNormX(m.x), root.videoNormY(m.y)); }
        onPressed: function(m) { video.sendMouseButton(tfButton(m.button), true, root.videoNormX(m.x), root.videoNormY(m.y)); }
        onReleased: function(m) { video.sendMouseButton(tfButton(m.button), false, root.videoNormX(m.x), root.videoNormY(m.y)); }
        onWheel: function(w) { video.sendWheel(w.angleDelta.y); }
    }

    Canvas {
        id: remoteCursor
        width: 32
        height: 32
        z: 10
        visible: video.cursorVisible
        property int shape: video.cursorShape
        property int hotspotX: shape === 13 ? 16 : (isCentered(shape) ? 16 : (shape === 4 ? 9 : 1))
        property int hotspotY: shape === 13 ? 1 : (isCentered(shape) ? 16 : (shape === 4 ? 3 : 1))
        x: root.videoContentRect().x + video.cursorX * root.videoContentRect().width - hotspotX
        y: root.videoContentRect().y + video.cursorY * root.videoContentRect().height - hotspotY

        function isCentered(s) {
            return (s >= 1 && s <= 3) || (s >= 5 && s <= 10);
        }

        function line(ctx, x1, y1, x2, y2, width, color) {
            ctx.beginPath();
            ctx.moveTo(x1, y1);
            ctx.lineTo(x2, y2);
            ctx.lineWidth = width;
            ctx.strokeStyle = color;
            ctx.lineCap = "round";
            ctx.stroke();
        }

        function arrowHead(ctx, x1, y1, x2, y2, width, color) {
            const a = Math.atan2(y2 - y1, x2 - x1);
            const len = 6;
            line(ctx, x1, y1, x2, y2, width, color);
            line(ctx, x2, y2, x2 - len * Math.cos(a - 0.65), y2 - len * Math.sin(a - 0.65), width, color);
            line(ctx, x2, y2, x2 - len * Math.cos(a + 0.65), y2 - len * Math.sin(a + 0.65), width, color);
        }

        function doubleArrow(ctx, x1, y1, x2, y2, width, color) {
            arrowHead(ctx, x1, y1, x2, y2, width, color);
            arrowHead(ctx, x2, y2, x1, y1, width, color);
        }

        function drawArrow(ctx) {
            ctx.beginPath();
            ctx.moveTo(1, 1);
            ctx.lineTo(1, 22);
            ctx.lineTo(5.5, 17.5);
            ctx.lineTo(8.5, 26);
            ctx.lineTo(11.5, 24.5);
            ctx.lineTo(8.8, 16.5);
            ctx.lineTo(15, 16.5);
            ctx.closePath();
            ctx.fillStyle = "white";
            ctx.fill();
            ctx.lineWidth = 1.4;
            ctx.strokeStyle = "black";
            ctx.stroke();
        }

        function drawIBeam(ctx) {
            line(ctx, 10, 5, 22, 5, 5, "black");
            line(ctx, 10, 27, 22, 27, 5, "black");
            line(ctx, 16, 5, 16, 27, 5, "black");
            line(ctx, 10, 5, 22, 5, 2, "white");
            line(ctx, 10, 27, 22, 27, 2, "white");
            line(ctx, 16, 5, 16, 27, 2, "white");
        }

        function drawHourglass(ctx, ox, oy, scale) {
            ctx.beginPath();
            ctx.moveTo(ox + 4 * scale, oy + 2 * scale);
            ctx.lineTo(ox + 16 * scale, oy + 2 * scale);
            ctx.lineTo(ox + 11 * scale, oy + 10 * scale);
            ctx.lineTo(ox + 16 * scale, oy + 18 * scale);
            ctx.lineTo(ox + 4 * scale, oy + 18 * scale);
            ctx.lineTo(ox + 9 * scale, oy + 10 * scale);
            ctx.closePath();
            ctx.fillStyle = "white";
            ctx.fill();
            ctx.lineWidth = 1.4;
            ctx.strokeStyle = "black";
            ctx.stroke();
        }

        function drawHand(ctx) {
            ctx.beginPath();
            ctx.moveTo(9, 29);
            ctx.lineTo(9, 17);
            ctx.lineTo(7, 14);
            ctx.lineTo(9, 11);
            ctx.lineTo(12, 14);
            ctx.lineTo(12, 5);
            ctx.lineTo(15, 5);
            ctx.lineTo(15, 14);
            ctx.lineTo(17, 11);
            ctx.lineTo(20, 13);
            ctx.lineTo(19, 17);
            ctx.lineTo(23, 16);
            ctx.lineTo(25, 19);
            ctx.lineTo(21, 29);
            ctx.closePath();
            ctx.fillStyle = "white";
            ctx.fill();
            ctx.lineWidth = 1.3;
            ctx.strokeStyle = "black";
            ctx.stroke();
        }

        function drawNo(ctx) {
            ctx.beginPath();
            ctx.arc(16, 16, 10, 0, Math.PI * 2);
            ctx.fillStyle = "white";
            ctx.fill();
            ctx.lineWidth = 2;
            ctx.strokeStyle = "black";
            ctx.stroke();
            line(ctx, 9, 23, 23, 9, 3, "black");
        }

        function drawResize(ctx, shape) {
            const black = 5, white = 2;
            if (shape === 6) {
                doubleArrow(ctx, 16, 4, 16, 28, black, "black");
                doubleArrow(ctx, 4, 16, 28, 16, black, "black");
                doubleArrow(ctx, 16, 4, 16, 28, white, "white");
                doubleArrow(ctx, 4, 16, 28, 16, white, "white");
            } else if (shape === 7) {
                doubleArrow(ctx, 16, 4, 16, 28, black, "black");
                doubleArrow(ctx, 16, 4, 16, 28, white, "white");
            } else if (shape === 8) {
                doubleArrow(ctx, 4, 16, 28, 16, black, "black");
                doubleArrow(ctx, 4, 16, 28, 16, white, "white");
            } else if (shape === 9) {
                doubleArrow(ctx, 7, 7, 25, 25, black, "black");
                doubleArrow(ctx, 7, 7, 25, 25, white, "white");
            } else {
                doubleArrow(ctx, 7, 25, 25, 7, black, "black");
                doubleArrow(ctx, 7, 25, 25, 7, white, "white");
            }
        }

        onShapeChanged: requestPaint()

        onPaint: {
            const ctx = getContext("2d");
            ctx.clearRect(0, 0, width, height);
            if (shape === 1)
                drawIBeam(ctx);
            else if (shape === 2)
                drawHourglass(ctx, 6, 6, 1.1);
            else if (shape === 3) {
                line(ctx, 16, 4, 16, 28, 5, "black");
                line(ctx, 4, 16, 28, 16, 5, "black");
                line(ctx, 16, 4, 16, 28, 2, "white");
                line(ctx, 4, 16, 28, 16, 2, "white");
            } else if (shape === 4)
                drawHand(ctx);
            else if (shape === 5)
                drawNo(ctx);
            else if (shape >= 6 && shape <= 10)
                drawResize(ctx, shape);
            else if (shape === 11) {
                drawArrow(ctx);
                drawHourglass(ctx, 14, 13, 0.7);
            } else if (shape === 12) {
                drawArrow(ctx);
                ctx.font = "bold 15px sans-serif";
                ctx.lineWidth = 3;
                ctx.strokeStyle = "black";
                ctx.strokeText("?", 16, 28);
                ctx.fillStyle = "white";
                ctx.fillText("?", 16, 28);
            } else if (shape === 13) {
                arrowHead(ctx, 16, 28, 16, 2, 5, "black");
                arrowHead(ctx, 16, 28, 16, 2, 2, "white");
            } else
                drawArrow(ctx);
        }
    }

    Rectangle {
        anchors.left: parent.left
        anchors.top: parent.top
        anchors.margins: 8
        width: stats.implicitWidth + 12
        height: stats.implicitHeight + 8
        color: "#a0000000"
        visible: stats.text.length > 0

        Text {
            id: stats
            anchors.centerIn: parent
            text: video.statsText
            color: "#40ff40"
            font.family: "Consolas"
            font.pixelSize: 13
        }
    }
}
