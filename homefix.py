import io
import re

# ============ HomePage.qml: persistence + autostart + caching ============
p = 'control/qml/HomePage.qml'
t = io.open(p, encoding='utf-8').read()

old = '''        property string savedPermanentPassword: ""
    }'''
new = '''        property string savedPermanentPassword: ""
        property bool savedAllowRemote: false
        // Cached copies of the host-owned credentials. The host persists its
        // temporary password across restarts (rotating only on use), so the
        // last-seen values stay accurate while the backend is off - which is
        // what lets the home card show them unconditionally.
        property string savedTempPassword: ""
        property string savedDeviceId: ""
    }'''
assert t.count(old) == 1, 'persisted anchor'
t = t.replace(old, new)

old = '''    HostProcess {
        id: hostBackend
    }'''
new = '''    HostProcess {
        id: hostBackend

        onPasswordChanged: {
            if (password.length > 0)
                persisted.savedTempPassword = password;
        }
        onDeviceIdChanged: {
            if (deviceId.length > 0)
                persisted.savedDeviceId = deviceId;
        }
    }'''
assert t.count(old) == 1, 'backend anchor'
t = t.replace(old, new)

old = '''    Component.onCompleted: {
        if (persisted.savedPermanentPassword.length === 0 && legacyPersisted.savedPermanentPin.length > 0) {
            persisted.savedPermanentPassword = legacyPersisted.savedPermanentPin;
            legacyPersisted.savedPermanentPin = "";
        }
    }'''
new = '''    Component.onCompleted: {
        if (persisted.savedPermanentPassword.length === 0 && legacyPersisted.savedPermanentPin.length > 0) {
            persisted.savedPermanentPassword = legacyPersisted.savedPermanentPin;
            legacyPersisted.savedPermanentPin = "";
        }
        // The allow-remote toggle is persistent user intent: honor it at
        // startup so the machine stays shareable across app restarts.
        if (persisted.savedAllowRemote && hostBackend.available && !hostBackend.running) {
            hostBackend.start(persisted.savedHostPort, persisted.savedFps, persisted.savedBitrate,
                              persisted.savedCodecIndex === 0 ? "hevc" : "h264",
                              persisted.savedMonitor, persisted.savedAdaptive, persisted.savedPermanentPassword,
                              persisted.savedRelay, persisted.savedForceRelay);
        }
    }'''
assert t.count(old) == 1, 'completed anchor'
t = t.replace(old, new)

io.open(p, 'w', encoding='utf-8', newline='\n').write(t)
print('HomePage ok')
